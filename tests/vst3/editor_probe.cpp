#include "editor_channel.hpp"
#include "fixture_editor.hpp"
#include <fstream>

namespace {
using namespace kj;
using namespace kj::vst3;
using namespace kj::vst3::isolation;
namespace p = kj::vst3::isolation::presentation;

class Desktop final : public juce::DocumentWindow {
public:
    Desktop() : DocumentWindow("KJ editor verification", juce::Colours::grey, closeButton) {
        centreWithSize(700, 500);
        setVisible(true);
    }
    void closeButtonPressed() override {}
};

template<class ReadyCheck>
void until(ReadyCheck predicate, const char* failure, DWORD timeout = 12000) {
    const auto deadline = GetTickCount64() + timeout;
    while (!predicate()) {
        check(GetTickCount64() < deadline, failure);
        MSG message{};
        for (int i = 0; i < 32 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    }
}
// Another application: a process whose window covers the desktop, and which hands the foreground back like Alt+Tab does.
struct Outsider {
    Handle process, thread, leave, enter;
    HWND window{};
    Outsider() {
        const auto name = "Local\\KJ-Outsider-" + juce::Uuid().toString();
        leave.value = CreateEventW(nullptr, FALSE, FALSE, (name + "-leave").toWideCharPointer());
        enter.value = CreateEventW(nullptr, FALSE, FALSE, (name + "-enter").toWideCharPointer());
        check(leave.value && enter.value, "outsider events");
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
        std::wstring line(("\"" + exe + "\" --isolation-outsider " + name).toWideCharPointer());
        STARTUPINFOW startup{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION info{};
        check(CreateProcessW(exe.toWideCharPointer(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info) != 0,
              "outsider process");
        process.value = info.hProcess;
        thread.value = info.hThread;
        until([&] { return (window = FindWindowW(nullptr, name.toWideCharPointer())) != nullptr; }, "outsider window");
    }
    ~Outsider() {
        TerminateProcess(process.value, 0);
        WaitForSingleObject(process.value, 2000);
    }
    void cover() {
        AllowSetForegroundWindow(GetProcessId(process.value));
        SetEvent(enter.value);
        until([&] { return GetForegroundWindow() == window; }, "outsider did not get the foreground", 3000);
        Sleep(50);
    }
    void give(HWND target) {
        SetPropW(window, L"KJ-target", target);
        SetEvent(leave.value);
        until([&] { return GetForegroundWindow() == target; }, "KJ did not get the foreground back", 3000);
    }
};

void cycle(std::ostream& out, const ScanEntry& entry, const DeviceState& state, HWND main,
           const wchar_t* phase, HANDLE trigger) {
    const auto before = Reservation::count();
    const auto begin = now();
    const bool crash = phase[0] == L'C';
    const bool hangs = phase[0] == L'H';
    const auto stage = std::wstring_view(phase).substr(1);
    check(SetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", phase) != 0, "test phase");
    if (stage == L"create") SetEvent(trigger);
    auto future = p::launch(entry, state, main);
    until([&] { return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }, "worker");
    auto child = future.get();
    Handle process;
    check(DuplicateHandle(GetCurrentProcess(), child->peer.process.value, GetCurrentProcess(), &process.value,
                          0, FALSE, DUPLICATE_SAME_ACCESS) != 0, "process handle");
    const auto initial = GetTickCount64();
    auto capture = std::make_unique<p::Capture>();
    bool refuse{};
    int commits{};
    const auto exchange = [&](p::Action action) {
        child->submit(action);
        until([&] { return child->peer.wait(0, 0) == WAIT_OBJECT_0; }, "no editor response", 1500);
        *capture = child->view.data->capture;
        check(child->link.receive(*capture, entry.description.isInstrument, [&](auto) {
            if (refuse) throw Error(ErrorCode::conflict, "Injected revision conflict");
            ++commits;
        }) && !capture->reply.failed, "invalid response");
    };
    out << entry.type << " " << juce::String(phase).toStdString() << std::flush;
    if (stage != L"create") {
        until([&] { return child->ready(); }, "no window");
        exchange(p::Action::front);
        const auto hwnd = child->window;
        PROCESS_MEMORY_COUNTERS_EX memory{};
        check(GetProcessMemoryInfo(process.value, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                                   sizeof memory) != 0, "memory");
        out << " open_ms=" << 1000.0 * static_cast<double>(now() - begin) / static_cast<double>(frequency)
            << " private_bytes=" << memory.PrivateUsage << std::flush;
        const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        check(IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER) && (style & WS_EX_TOOLWINDOW) &&
              !(style & (WS_EX_APPWINDOW | WS_EX_TOPMOST)), "wrong editor ownership or styles");
        check(!GetModuleHandleW(binary_file(juce::File(entry.description.fileOrIdentifier)).getFileName().toWideCharPointer()),
              "vendor module in parent");
        if (!crash && !hangs) {
            const auto time = now();
            exchange(p::Action::differs);
            check(!capture->reply.changed, "fresh editor differs");
            out << " differs_ms=" << 1000.0 * static_cast<double>(now() - time) / static_cast<double>(frequency);
            if (entry.description.isInstrument) {
                check(test::edit_fixture_level(hwnd, 10), "fixture modal");
                HWND dialog{};
                until([&] {
                    EnumThreadWindows(GetWindowThreadProcessId(hwnd, nullptr), [](HWND candidate, LPARAM data) -> BOOL {
                        wchar_t caption[64]{};
                        if (GetWindowTextW(candidate, caption, 64) && juce::String(caption) == "KJ fixture modal")
                            *reinterpret_cast<HWND*>(data) = candidate;
                        return TRUE;
                    }, reinterpret_cast<LPARAM>(&dialog));
                    return dialog && IsWindowVisible(dialog);
                }, "missing modal", 3000);
                exchange(p::Action::differs);
                check(IsWindow(dialog) && PostMessageW(dialog, WM_CLOSE, 0, 0), "modal was not responsive");
                until([&] { return !IsWindow(dialog); }, "modal did not close", 3000);
            } else {
                std::array<float, 4096> input{};
                for (auto rate : {44100u, 48000u}) {
                    for (int i = 0; i < 3; ++i) child->view.data->monitor.push(input, input, rate);
                    exchange(p::Action::service);
                    const auto& ring = child->view.data->monitor;
                    check(ring.written == ring.read && ring.read == (rate == 44100 ? 32u : 64u),
                          "monitor overflow or drain");
                }
            }
            check(test::edit_fixture_level(hwnd, 1) && test::edit_fixture_level(hwnd, 2), "gesture");
            refuse = true;
            bool rejected{};
            try { exchange(p::Action::checkpoint); }
            catch (const Error& e) { rejected = e.code == ErrorCode::conflict; }
            check(rejected && child->link.dirty() && !commits, "refusal lost pending edit");
            refuse = false;
            exchange(p::Action::checkpoint);
            exchange(p::Action::differs);
            check(commits == 1 && !child->link.dirty(), "retry did not settle once");
            RECT original{};
            GetWindowRect(hwnd, &original);
            check(test::edit_fixture_level(hwnd, 3), "vendor resize");
            until([&] {
                RECT changed{};
                GetWindowRect(hwnd, &changed);
                return changed.right - changed.left != original.right - original.left;
            }, "frame did not follow resize", 1500);
            ShowWindow(main, SW_MINIMIZE);
            exchange(p::Action::service);
            check(!IsWindowVisible(hwnd), "editor stayed visible");
            ShowWindow(main, SW_RESTORE);
            exchange(p::Action::service);
            check(IsWindowVisible(hwnd), "editor stayed hidden");
            exchange(p::Action::front);
            {
                // #238: Alt+Tab away and back, to the main window and to a KJ dialog, then the editor LED.
                Outsider other;
                const auto raised = [&](DWORD limit) {
                    const auto deadline = GetTickCount64() + limit;
                    while (!p::is_above(hwnd, main) && GetTickCount64() < deadline) exchange(p::Action::service);
                    return p::is_above(hwnd, main);
                };
                const auto away = [&] {
                    other.cover();
                    for (int i = 0; i < 5; ++i) exchange(p::Action::service);
                    check(p::is_above(other.window, hwnd) && p::is_above(other.window, main), "editor covers another application");
                };
                DWORD lock{};
                SystemParametersInfoW(SPI_GETFOREGROUNDLOCKTIMEOUT, 0, &lock, 0);
                out << " lock=" << lock << std::flush;
                for (const DWORD timeout : {lock, DWORD{200000}}) {
                    out << " set=" << SystemParametersInfoW(SPI_SETFOREGROUNDLOCKTIMEOUT, 0, reinterpret_cast<void*>(static_cast<UINT_PTR>(timeout)), 0);
                    for (const int permit : {0, 1, 2}) {
                        child->permit = permit;
                        away();
                        other.give(main);
                        out << " | permit=" << permit << " raised=" << raised(500) << " granted=" << child->granted << std::flush;
                        away();
                        other.give(main);
                        const auto time = GetTickCount64();
                        exchange(p::Action::front);
                        Sleep(50);
                        out << " front above=" << p::is_above(hwnd, main) << " foreground=" << (GetForegroundWindow() == hwnd) << " main=" << (GetForegroundWindow() == main)
                            << " granted=" << child->granted << " direct=" << child->direct << " first=" << reinterpret_cast<INT_PTR>(GetPropW(hwnd, L"KJ-first"))
                            << " second=" << reinterpret_cast<INT_PTR>(GetPropW(hwnd, L"KJ-second")) << " ms=" << GetTickCount64() - time << std::flush;
                    }
                }
                away();
                other.give(main);
                check(raised(2000), "editor stayed behind KJ");
                check(GetForegroundWindow() == main && p::is_above(main, other.window), "editor took the focus from KJ");
                Desktop dialog;
                const auto owned = static_cast<HWND>(dialog.getWindowHandle());
                SetWindowLongPtrW(owned, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(main));
                away();
                other.give(owned);
                check(raised(2000), "editor stayed behind KJ and its dialog");
                check(p::is_above(owned, hwnd) && GetForegroundWindow() == owned, "editor covers a KJ dialog");
                away();
                other.give(main);
                exchange(p::Action::front);
                until([&] { return p::is_above(hwnd, main) && GetForegroundWindow() == hwnd; }, "Editor open left the editor behind", 1000);
                check(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) && !GetWindow(hwnd, GW_OWNER), "raised editor changed its styles");
            }
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            until([&] { exchange(p::Action::service); return capture->reply.closing != 0; }, "close", 1500);
        } else {
            SetEvent(trigger);
            if (stage == L"capture") child->submit(p::Action::differs);
            if (stage == L"gesture") test::edit_fixture_level(hwnd, 1);
            if (stage == L"close") child->submit(p::Action::close);
        }
    }
    if (crash || hangs) {
        until([&] { return WaitForSingleObject(trigger, 0) == WAIT_TIMEOUT; }, "trigger not consumed");
        if (crash) {
            DWORD code{};
            until([&] { return WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0; }, "no exit");
            check(GetExitCodeProcess(process.value, &code) && code == 75, "wrong exit");
        } else {
            check(WaitForSingleObject(process.value, 100) == WAIT_TIMEOUT, "hang exited");
            if (stage == L"idle") {
                child->submit(p::Action::service);
                check(child->peer.wait(0, 100) == WAIT_TIMEOUT, "idle child still replied");
            }
            const auto sent = GetTickCount64();
            check(PostMessageW(main, WM_APP + 93, 0, 0) != 0, "desktop post");
            MSG message{};
            check(PeekMessageW(&message, main, WM_APP + 93, WM_APP + 93, PM_REMOVE) != 0,
                  "desktop input queue blocked");
            ShowWindow(main, SW_MINIMIZE);
            ShowWindow(main, SW_RESTORE);
            check(GetTickCount64() - sent < 500, "desktop stalled");
        }
    }
    p::retire(std::move(child));
    until([&] { return WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0 && Reservation::count() == before; },
          "editor or reservation leaked", 3000);
    if (!hangs && !crash) {
        DWORD code{};
        check(GetExitCodeProcess(process.value, &code) && code == 0, "unclean editor exit");
    }
    out << " PASS elapsed_ms=" << GetTickCount64() - initial << std::endl;
}
} // namespace

// The process behind Outsider.
int run_outsider(const juce::String& name) {
    const Handle leave(OpenEventW(SYNCHRONIZE, FALSE, (name + "-leave").toWideCharPointer()));
    const Handle enter(OpenEventW(SYNCHRONIZE, FALSE, (name + "-enter").toWideCharPointer()));
    const auto window = CreateWindowExW(0, L"STATIC", name.toWideCharPointer(), WS_POPUP | WS_VISIBLE, 0, 0,
        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!leave.value || !enter.value || !window) return 1;
    const HANDLE events[]{leave.value, enter.value};
    for (;;) {
        const auto signal = MsgWaitForMultipleObjects(2, events, FALSE, 60000, QS_ALLINPUT);
        if (signal == WAIT_OBJECT_0) SetForegroundWindow(static_cast<HWND>(GetPropW(window, L"KJ-target")));
        else if (signal == WAIT_OBJECT_0 + 1) {
            SetForegroundWindow(window);
            // The musician works here: the last input belongs to this process.
            std::array<INPUT, 2> key{};
            for (auto& event : key) { event.type = INPUT_KEYBOARD; event.ki.wVk = VK_F15; }
            key[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(2, key.data(), sizeof(INPUT));
        }
        else if (signal != WAIT_OBJECT_0 + 2) return 0;
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

void verify_editor_windows(std::ostream& out, const std::array<kj::vst3::ScanEntry, 2>& entries) {
    Desktop desktop;
    const auto name = "Local\\KJ-Editor-" + juce::Uuid().toString();
    const Handle trigger(CreateEventW(nullptr, TRUE, FALSE, name.toWideCharPointer()));
    check(trigger.value && SetEnvironmentVariableW(L"KJ_TEST_EDITOR_EVENT", name.toWideCharPointer()), "test event");
    DeviceCatalog catalog;
    Host host(catalog);
    for (const auto& entry : entries) {
        const auto id = host.admit(entry);
        const auto state = entry.description.isInstrument ? catalog.defaults(id) : catalog.effect_defaults(id);
        for (const auto* phase : {L"normal", L"Ccreate", L"Hcreate", L"Cidle", L"Hidle", L"Ccapture",
                                  L"Hcapture", L"Cgesture", L"Hgesture", L"Cclose", L"Hclose", L"reopen"})
            cycle(out, entry, state, static_cast<HWND>(desktop.getWindowHandle()), phase, trigger.value);
    }
}
