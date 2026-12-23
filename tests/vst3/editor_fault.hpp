#pragma once

#include <windows.h>
#include <cwchar>

// Only the disposable editor consumes this test's named auto-reset event.
// Arming after ready distinguishes capture/monitor faults from initialization.
namespace kj::test {
inline void editor_fault(const wchar_t* phase) {
    if (!std::wcsstr(GetCommandLineW(), L" --vst3-editor-child ")) return;
    wchar_t target[32]{}, name[128]{};
    const auto length = GetEnvironmentVariableW(L"KJ_TEST_EDITOR_PHASE", target, 32);
    if (!length || length >= 32 || std::wcscmp(target + 1, phase)) return;
    const auto size = GetEnvironmentVariableW(L"KJ_TEST_EDITOR_EVENT", name, 128);
    if (!size || size >= 128) return;
    const auto event = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
    if (!event) return;
    const auto armed = WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
    if (armed) ResetEvent(event);
    CloseHandle(event);
    if (!armed) return;
    if (*target == L'H') Sleep(INFINITE);
    if (*target == L'C') TerminateProcess(GetCurrentProcess(), 75);
}
} // namespace kj::test
