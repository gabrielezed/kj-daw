#include "test_support.hpp"
#include <kj/composition.hpp>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <thread>
#include <tlhelp32.h>
#include <vector>

namespace {
using namespace kj;
using namespace kj::clap_test;

void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

template<class Predicate>
bool until(Predicate predicate, DWORD timeout = 5000) {
    const auto deadline = GetTickCount64() + timeout;
    for (;;) {
        pump();
        if (predicate()) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(2);
    }
}

std::vector<DWORD> child_processes() {
    std::vector<DWORD> result;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ParentProcessID == GetCurrentProcessId()) result.push_back(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

bool contains(const std::vector<DWORD>& values, DWORD value) {
    return std::ranges::find(values, value) != values.end();
}

HWND window_for_process(const std::vector<DWORD>& pids, const juce::String& title = {},
                        const wchar_t* class_name = nullptr, bool visible_only = false,
                        const wchar_t* exclude_class = nullptr) {
    struct Search {
        const std::vector<DWORD>& pids;
        juce::String title;
        const wchar_t* class_name;
        const wchar_t* exclude_class;
        bool visible_only;
        HWND result{};
    } search{pids, title, class_name, exclude_class, visible_only};
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(data);
        DWORD pid{};
        if (!GetWindowThreadProcessId(hwnd, &pid) || !contains(s.pids, pid)) return TRUE;
        if (s.visible_only && !IsWindowVisible(hwnd)) return TRUE;
        wchar_t name[128]{};
        if (!GetClassNameW(hwnd, name, 128)) return TRUE;
        if (s.class_name && std::wcscmp(name, s.class_name) != 0) return TRUE;
        if (s.exclude_class && std::wcscmp(name, s.exclude_class) == 0) return TRUE;
        if (!s.title.isEmpty()) {
            wchar_t text[512]{};
            if (!GetWindowTextW(hwnd, text, 512) || juce::String(text) != s.title) return TRUE;
        }
        s.result = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

HWND child_of_class(HWND parent, const wchar_t* class_name) {
    struct Search {
        const wchar_t* class_name;
        HWND result{};
    } search{class_name};
    EnumChildWindows(parent, [](HWND hwnd, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(data);
        wchar_t name[128]{};
        if (GetClassNameW(hwnd, name, 128) && std::wcscmp(name, s.class_name) == 0) {
            s.result = hwnd;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

void click_edit(HWND window, bool secondary = false) {
    const LPARAM position = MAKELPARAM(20, 20);
    PostMessageW(window, secondary ? WM_RBUTTONDOWN : WM_LBUTTONDOWN,
                 secondary ? MK_RBUTTON : MK_LBUTTON, position);
    PostMessageW(window, secondary ? WM_RBUTTONUP : WM_LBUTTONUP, 0, position);
}

struct MainWindow {
    HWND hwnd{};
    MainWindow() {
        static const wchar_t* name = L"KJClapEditorTestMain";
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = name;
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(0, name, L"KJ CLAP Editor Test", WS_OVERLAPPEDWINDOW,
                               100, 100, 700, 500, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    ~MainWindow() { if (hwnd) DestroyWindow(hwnd); }
};

struct Recorder {
    std::vector<std::pair<std::string, ParameterValue>> previews;
    int cancels{};
    std::vector<DeviceState> commits;
    std::vector<std::optional<DeviceParameter>> edits;
    std::vector<juce::String> reports;
    ParameterSink sink() {
        return [this](std::string_view id, ParameterValue value) {
            if (id.empty()) ++cancels;
            else previews.emplace_back(std::string(id), value);
            return true;
        };
    }
};

juce::String provider_title(const InstrumentProvider& provider) {
    return juce::String::fromUTF8(provider.name.data(), static_cast<int>(provider.name.size()));
}

bool open_session(EditorSession& session, const ParameterSink& sink, const std::vector<DWORD>&) {
    if (session.front) session.front();
    const auto deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline) {
        pump();
        if (session.phase && session.phase() == EditorPhase::failed) return false;
        session.service(sink);
        const auto pids = child_processes();
        if (window_for_process(pids, {}, nullptr, true) != nullptr &&
            session.phase && session.phase() == EditorPhase::open)
            return true;
        if (session.phase && session.phase() == EditorPhase::open && session.front) session.front();
        Sleep(3);
    }
    return false;
}

bool drive_until(EditorSession& session, const ParameterSink& sink, auto&& predicate, DWORD timeout = 5000) {
    const auto deadline = GetTickCount64() + timeout;
    for (;;) {
        pump();
        session.service(sink);
        if (predicate()) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(3);
    }
}

void drive_ticks(EditorSession& session, const ParameterSink& sink, int ticks) {
    for (int i = 0; i < ticks; ++i) {
        session.service(sink);
        Sleep(3);
    }
    pump();
}

bool wait_process_exit(DWORD pid, DWORD timeout = 3000) {
    const auto handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!handle) return true;
    const auto result = WaitForSingleObject(handle, timeout);
    CloseHandle(handle);
    return result != WAIT_TIMEOUT;
}

struct EnvValue {
    std::wstring name;
    bool present{};
    std::wstring value;
    explicit EnvValue(const wchar_t* target) : name(target) {
        wchar_t buffer[512]{};
        const auto size = GetEnvironmentVariableW(target, buffer, 512);
        if (size && size < 512) {
            present = true;
            value.assign(buffer, size);
        }
    }
    ~EnvValue() { SetEnvironmentVariableW(name.c_str(), present ? value.c_str() : nullptr); }
};

struct FaultEvent {
    std::wstring name;
    HANDLE handle{};
    explicit FaultEvent(const juce::String& prefix) {
        name = prefix.toWideCharPointer();
        handle = CreateEventW(nullptr, FALSE, FALSE, name.c_str());
    }
    ~FaultEvent() { if (handle) CloseHandle(handle); }
};

void prepare_variant(const juce::File& source, const juce::File& directory, const char* name) {
    const auto target = directory.getChildFile(name);
    if (!copy_exact(source, target)) throw std::runtime_error("Could not copy the CLAP fixture variant");
}
} // namespace

int verify_clap_editor(const juce::File& instrument, const juce::File& effect, juce::File directory) {
    directory = directory.getNonexistentChildFile("clap-editor-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        const auto instrumentScan = clap::scan_isolated(instrument, {});
        const auto effectScan = clap::scan_isolated(effect, {});
        require(instrumentScan.size() == 1 && instrumentScan.front().instrument, "Expected one CLAP instrument");
        require(effectScan.size() == 1 && !effectScan.front().instrument, "Expected one CLAP effect");
        MainWindow main;
        const auto children = [&] { return child_processes(); };

        // Embedded instrument editor through the real isolated EditorSession.
        {
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(instrumentScan.front());
            const auto* provider = devices.find(type);
            require(provider != nullptr && provider->format == "CLAP" && host.has_editor(provider),
                    "CLAP instrument editor or format metadata was not advertised");
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.defaults(type), main.hwnd,
                [&](DeviceState next, std::optional<DeviceParameter> edit) {
                    recorder.commits.push_back(std::move(next));
                    recorder.edits.push_back(std::move(edit));
                }, [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(open_session(session, sink, {}), "CLAP instrument editor did not open");
            const auto pids = children();
            require(!pids.empty(), "CLAP editor child process missing");
            HWND editor{};
            require(until([&] {
                editor = window_for_process(pids, provider_title(*provider), nullptr, true);
                return editor != nullptr;
            }, 3000), "CLAP instrument editor window did not appear");
            const auto style = GetWindowLongPtrW(editor, GWL_EXSTYLE);
            require((style & WS_EX_TOOLWINDOW) && !(style & (WS_EX_APPWINDOW | WS_EX_TOPMOST)) &&
                    !GetWindow(editor, GW_OWNER), "CLAP editor window ownership or styles are wrong");
            require(!GetModuleHandleW(instrument.getFileName().toWideCharPointer()), "Vendor module loaded in desktop");
            HWND fixture{};
            require(until([&] {
                fixture = child_of_class(editor, L"KJClapFixtureWindow");
                return fixture != nullptr;
            }, 2000), "CLAP embedded fixture window missing");
            require(GetParent(fixture) != nullptr && GetAncestor(fixture, GA_ROOT) == editor,
                    "CLAP embedded window is not inside the host window");

            // The plug-in's first show changes its own state without input (ADR-125).
            drive_ticks(session, sink, 12);
            require(recorder.commits.empty(), "CLAP own change was committed without a cause");
            require(session.differs && !session.differs(), "CLAP own change was reported as an edit");
            require(session.dirty && !session.dirty(), "CLAP own change left the editor pending");
            session.checkpoint();
            require(recorder.commits.empty(), "CLAP checkpoint committed an own change");

            // Minimize/restore follows the host window.
            ShowWindow(main.hwnd, SW_MINIMIZE);
            require(until([&] { drive_ticks(session, sink, 1); return !IsWindowVisible(editor); }, 2000),
                    "CLAP editor stayed visible when the main window was minimized");
            ShowWindow(main.hwnd, SW_RESTORE);
            require(until([&] { drive_ticks(session, sink, 1); return IsWindowVisible(editor); }, 2000),
                    "CLAP editor did not return with the main window");

            click_edit(fixture);
            require(drive_until(session, sink, [&] { return !recorder.previews.empty(); }, 3000),
                    "CLAP editor did not report a parameter preview");
            require(recorder.previews.back().first == "p10" &&
                        std::holds_alternative<double>(recorder.previews.back().second) &&
                        std::abs(std::get<double>(recorder.previews.back().second) - 0.75) < 1e-9,
                    "CLAP editor preview value is wrong");
            const auto inverse = session.preview_revert ? session.preview_revert() : std::nullopt;
            require(inverse && inverse->id == "p10" && std::holds_alternative<double>(inverse->value) &&
                        std::abs(std::get<double>(inverse->value) - 0.25) < 1e-9,
                    "CLAP editor did not verify the parameter inverse");
            require(drive_until(session, sink, [&] { return recorder.commits.size() == 1; }, 4000),
                    "CLAP editor did not commit the edited parameter");
            const auto committed = decode_fixture(recorder.commits.back());
            require(committed.parameters.size() >= 1 && std::abs(committed.parameters[0] - 0.75) < 1e-9,
                    "CLAP committed parameter is wrong");
            require(std::abs(committed.trim - 1.25f) < 1e-6f, "CLAP own change was not carried with the edit");
            drive_ticks(session, sink, 12);
            require(recorder.commits.size() == 1, "CLAP editor committed more than once");
            require(session.differs && !session.differs(), "CLAP editor stayed different after commit");

            // Restore a committed state and verify the fresh parameter comes back.
            const auto before = devices.defaults(type);
            require(static_cast<bool>(session.restore), "CLAP editor restore unavailable");
            session.restore(before);
            drive_ticks(session, sink, 6);
            recorder.previews.clear();
            click_edit(fixture);
            require(drive_until(session, sink, [&] { return !recorder.previews.empty(); }, 3000),
                    "CLAP editor did not preview after restore");
            const auto restoredInverse = session.preview_revert ? session.preview_revert() : std::nullopt;
            require(restoredInverse && std::holds_alternative<double>(restoredInverse->value) &&
                        std::abs(std::get<double>(restoredInverse->value) - 0.25) < 1e-9,
                    "CLAP editor restore did not reset the plug-in state");
            require(drive_until(session, sink, [&] { return recorder.commits.size() == 2; }, 4000),
                    "CLAP editor did not commit after restore");
            const auto restored = decode_fixture(recorder.commits.back());
            require(std::abs(restored.trim - 1.0f) < 1e-6f,
                    "CLAP restore did not reload the committed state");

            RECT beforeRect{}, afterRect{};
            GetWindowRect(editor, &beforeRect);
            PostMessageW(fixture, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(10, 10));
            require(until([&] {
                drive_ticks(session, sink, 1);
                GetWindowRect(editor, &afterRect);
                return afterRect.right - afterRect.left > beforeRect.right - beforeRect.left &&
                       afterRect.bottom - afterRect.top > beforeRect.bottom - beforeRect.top;
            }, 2000), "CLAP editor did not follow a plug-in-initiated resize");
            drive_ticks(session, sink, 4);
            require(recorder.commits.size() == 2, "CLAP resize created a spurious commit");

            PostMessageW(editor, WM_CLOSE, 0, 0);
            require(until([&] {
                drive_ticks(session, sink, 1);
                return session.take_close && session.take_close();
            }, 2000), "CLAP editor window close was not reported");
            const auto pid = pids.front();
            session.end();
            require(wait_process_exit(pid), "CLAP editor process did not exit after close");
            report("CLAP embedded instrument editor, own-change cause, preview/inverse, restore, resize and close passed.");
        }

        // Effect editor, monitor input and gain editing.
        {
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(effectScan.front());
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr && host.has_editor(provider), "CLAP effect editor was not advertised");
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.effect_defaults(type), main.hwnd,
                [&](DeviceState next, std::optional<DeviceParameter> edit) {
                    recorder.commits.push_back(std::move(next));
                    recorder.edits.push_back(std::move(edit));
                }, [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(open_session(session, sink, {}), "CLAP effect editor did not open");
            const auto pids = children();
            HWND editor{};
            require(until([&] {
                editor = window_for_process(pids, provider_title(*provider), nullptr, true);
                return editor != nullptr;
            }, 3000), "CLAP effect editor window did not appear");
            HWND fixture{};
            require(until([&] {
                fixture = child_of_class(editor, L"KJClapFixtureWindow");
                return fixture != nullptr;
            }, 2000), "CLAP effect fixture window missing");
            drive_ticks(session, sink, 12);
            require(recorder.commits.empty(), "CLAP effect own change was committed");
            std::array<float, 512> left{}, right{};
            left.fill(0.5f);
            right.fill(-0.5f);
            for (int i = 0; i < 3; ++i) {
                session.monitor(std::span<const float>(left), std::span<const float>(right), 48'000);
                drive_ticks(session, sink, 2);
            }
            require(recorder.commits.empty(), "CLAP effect monitoring created a false edit");
            click_edit(fixture);
            require(drive_until(session, sink, [&] { return recorder.commits.size() == 1; }, 4000),
                    "CLAP effect editor did not commit Gain");
            const auto committed = decode_fixture(recorder.commits.back());
            require(!committed.parameters.empty() && std::abs(committed.parameters[0] - 0.75) < 1e-9,
                    "CLAP effect committed Gain is wrong");
            const auto pid = pids.front();
            session.end();
            require(wait_process_exit(pid), "CLAP effect editor process did not exit");
            report("CLAP effect editor monitor and Gain edit passed.");
        }

        // Floating-only editor window: fallback, owner relation, edit and plugin-initiated close.
        {
            const auto path = directory.getChildFile("kj-clap-floating-only-instrument.clap");
            prepare_variant(instrument, directory, "kj-clap-floating-only-instrument.clap");
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1 && scan.front().instrument, "Floating-only CLAP fixture did not scan");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(scan.front());
            const auto* provider = devices.find(type);
            require(provider != nullptr && host.has_editor(provider), "Floating-only editor was not advertised");
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.defaults(type), main.hwnd,
                [&](DeviceState next, std::optional<DeviceParameter> edit) {
                    recorder.commits.push_back(std::move(next));
                    recorder.edits.push_back(std::move(edit));
                }, [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(open_session(session, sink, {}), "CLAP floating editor did not open");
            const auto pids = children();
            HWND floating{};
            require(until([&] {
                floating = window_for_process(pids, {}, L"KJClapFixtureWindow", true);
                return floating != nullptr;
            }, 3000), "CLAP floating plug-in window did not appear");
            HWND editor{};
            require(until([&] {
                editor = window_for_process(pids, provider_title(*provider), nullptr, true, L"KJClapFixtureWindow");
                return editor != nullptr;
            }, 3000), "CLAP floating host window missing");
            require(GetWindow(floating, GW_OWNER) == editor, "CLAP floating window is not transient to the host");
            drive_ticks(session, sink, 12);
            require(recorder.commits.empty(), "CLAP floating own change was committed");
            click_edit(floating);
            require(drive_until(session, sink, [&] { return recorder.commits.size() == 1; }, 4000),
                    "CLAP floating editor did not commit");
            const auto pid = pids.front();
            PostMessageW(floating, WM_CLOSE, 0, 0);
            require(until([&] {
                drive_ticks(session, sink, 1);
                return session.take_close && session.take_close();
            }, 3000), "CLAP floating window close was not reported");
            session.end();
            require(wait_process_exit(pid), "CLAP floating editor process did not exit");
            report("CLAP floating-only editor fallback, transient owner and close passed.");
        }

        // No GUI extension: no editor, processing still available.
        {
            const auto path = directory.getChildFile("kj-clap-no-window-instrument.clap");
            prepare_variant(instrument, directory, "kj-clap-no-window-instrument.clap");
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1 && scan.front().instrument, "No-window CLAP fixture did not scan");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(scan.front());
            const auto* provider = devices.find(type);
            require(provider != nullptr, "No-window CLAP fixture was not admitted");
            require(!host.has_editor(provider), "No-window CLAP fixture advertises an editor");
            rejects([&] {
                (void)host.open_editor(devices.defaults(type), main.hwnd,
                    [](DeviceState, std::optional<DeviceParameter>) {}, [] {}, [](juce::String) {});
            }, ErrorCode::missing, "No-window CLAP editor opened");
            auto processor = provider->create_processor(devices.defaults(type), {48'000, 256, 2, true});
            require(processor != nullptr, "No-window CLAP processor was not created");
            const auto timing = processor->activate();
            require(timing.latency == 0 && timing.tail == 0, "No-window CLAP timing changed");
            std::array<float, 256> left{}, right{};
            processor->process({0, {0}, 120'000, 4, 4, false}, {}, left, right);
            require(!processor->processing_failed(), "No-window CLAP processing failed");
            processor->deactivate();
            report("CLAP missing GUI keeps playback and refuses opening an editor.");
        }

        // Editor creation crash.
        {
            EnvValue phaseEnv(L"KJ_TEST_CLAP_EDITOR_PHASE"), eventEnv(L"KJ_TEST_CLAP_EDITOR_EVENT");
            const auto prefix = juce::String("Local\\KJClapEditorCreate-") + juce::Uuid().toString();
            FaultEvent event(prefix);
            require(event.handle != nullptr, "Cannot create editor fault event");
            SetEvent(event.handle);
            require(SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_EVENT", event.name.c_str()) != 0 &&
                        SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_PHASE", L"Ccreate") != 0,
                    "Cannot arm editor creation crash");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(instrumentScan.front());
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.defaults(type), main.hwnd,
                [&](DeviceState, std::optional<DeviceParameter>) { recorder.commits.emplace_back(); },
                [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(until([&] {
                session.service(sink);
                return session.phase && session.phase() == EditorPhase::failed;
            }, 4000), "CLAP editor creation crash did not fail the session");
            require(!recorder.reports.empty(), "CLAP editor creation crash was not reported");
            const auto pids = children();
            session.end();
            for (const auto pid : pids) wait_process_exit(pid);
            Sleep(100);
            report("CLAP editor creation crash isolated to the child.");
        }

        // Crash during capture after a preview keeps the inverse and loses only pending edits.
        {
            EnvValue phaseEnv(L"KJ_TEST_CLAP_EDITOR_PHASE"), eventEnv(L"KJ_TEST_CLAP_EDITOR_EVENT");
            const auto prefix = juce::String("Local\\KJClapEditorCapture-") + juce::Uuid().toString();
            FaultEvent event(prefix);
            require(event.handle != nullptr, "Cannot create capture fault event");
            require(SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_EVENT", event.name.c_str()) != 0 &&
                        SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_PHASE", L"Ccapture") != 0,
                    "Cannot arm capture crash");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(instrumentScan.front());
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.defaults(type), main.hwnd,
                [&](DeviceState, std::optional<DeviceParameter>) { recorder.commits.emplace_back(); },
                [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(open_session(session, sink, {}), "CLAP crash editor did not open");
            const auto pids = children();
            HWND editor{};
            require(until([&] {
                editor = window_for_process(pids, "KJ CLAP Instrument", nullptr, true);
                return editor != nullptr;
            }, 3000), "CLAP crash editor window missing");
            HWND fixture{};
            require(until([&] {
                fixture = child_of_class(editor, L"KJClapFixtureWindow");
                return fixture != nullptr;
            }, 2000), "CLAP crash fixture window missing");
            drive_ticks(session, sink, 12);
            click_edit(fixture);
            require(drive_until(session, sink, [&] { return !recorder.previews.empty(); }, 3000),
                    "CLAP crash editor did not preview");
            SetEvent(event.handle);
            require(until([&] {
                session.service(sink);
                return session.phase && session.phase() == EditorPhase::failed;
            }, 4000), "CLAP editor capture crash did not fail the session");
            require(recorder.commits.empty(), "CLAP editor committed during a crash");
            require(!recorder.reports.empty(), "CLAP editor crash was not reported");
            const auto inverse = session.preview_revert ? session.preview_revert() : std::nullopt;
            require(inverse && inverse->id == "p10" && std::holds_alternative<double>(inverse->value) &&
                        std::abs(std::get<double>(inverse->value) - 0.25) < 1e-9,
                    "CLAP editor crash lost the verified inverse");
            const auto pid = pids.front();
            session.end();
            require(wait_process_exit(pid), "CLAP crashed editor process was not reaped");
            report("CLAP editor capture crash preserved the preview inverse and discarded pending edits.");
        }

        // Hang during capture: boundary times out, editor turns unresponsive and close reaps it.
        {
            EnvValue phaseEnv(L"KJ_TEST_CLAP_EDITOR_PHASE"), eventEnv(L"KJ_TEST_CLAP_EDITOR_EVENT");
            const auto prefix = juce::String("Local\\KJClapEditorHang-") + juce::Uuid().toString();
            FaultEvent event(prefix);
            require(event.handle != nullptr, "Cannot create hang fault event");
            require(SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_EVENT", event.name.c_str()) != 0 &&
                        SetEnvironmentVariableW(L"KJ_TEST_CLAP_EDITOR_PHASE", L"Hcapture") != 0,
                    "Cannot arm capture hang");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(instrumentScan.front());
            Recorder recorder;
            const auto sink = recorder.sink();
            auto session = host.open_editor(devices.defaults(type), main.hwnd,
                [&](DeviceState, std::optional<DeviceParameter>) { recorder.commits.emplace_back(); },
                [] {}, [&](juce::String text) { recorder.reports.push_back(std::move(text)); });
            require(open_session(session, sink, {}), "CLAP hang editor did not open");
            const auto pids = children();
            HWND editor{};
            require(until([&] {
                editor = window_for_process(pids, "KJ CLAP Instrument", nullptr, true);
                return editor != nullptr;
            }, 3000), "CLAP hang editor window missing");
            HWND fixture{};
            require(until([&] {
                fixture = child_of_class(editor, L"KJClapFixtureWindow");
                return fixture != nullptr;
            }, 2000), "CLAP hang fixture window missing");
            drive_ticks(session, sink, 12);
            click_edit(fixture);
            require(drive_until(session, sink, [&] { return !recorder.previews.empty(); }, 3000),
                    "CLAP hang editor did not preview");
            SetEvent(event.handle);
            session.service(sink);
            Sleep(30);
            bool timed_out{};
            try {
                session.checkpoint();
            } catch (const Error& error) {
                timed_out = error.code == ErrorCode::conflict;
            }
            require(timed_out, "CLAP hung editor did not time out a boundary");
            require(session.phase && session.phase() == EditorPhase::unresponsive,
                    "CLAP hung editor was not marked unresponsive");
            const auto pid = pids.front();
            session.end();
            require(wait_process_exit(pid), "CLAP hung editor process was not reaped");
            report("CLAP editor capture hang marked the editor unresponsive and was reaped on close.");
        }

        report("PASS CLAP editor windows, cause, preview, restore, monitor, floating, missing GUI and faults.");
        return 0;
    } catch (const std::exception& error) {
        report(juce::String("FAIL ") + error.what());
        return 1;
    }
}
