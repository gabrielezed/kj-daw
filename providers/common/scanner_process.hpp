#pragma once

#include <juce_core/juce_core.h>
#include "child_job.hpp"
#include <array>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>

namespace kj::hosting {
namespace scanner_detail {
inline std::wstring quote(const std::wstring& argument) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const auto c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'\"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(2 * slashes, L'\\');
    return result + L"\"";
}
}

// Runs one disposable scanner child with a one-process job, a 12-second deadline and bounded output.
inline juce::String run_scanner_child(const juce::File& module, const std::wstring& role,
                                      std::size_t max_output, std::stop_token stop) {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    constrain_job(job.value);
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read{}, write{};
    if (!CreatePipe(&read, &write, &security, 4096))
        throw Error(ErrorCode::io, "Could not open scanner output pipe");
    const Handle input(read), output(write);
    std::array inherited{output.value};
    ProcessAttributes attributes(inherited);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = output.value;
    startup.StartupInfo.hStdError = output.value;
    startup.lpAttributeList = attributes.list;
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    auto command = scanner_detail::quote(exe.toWideCharPointer()) + L" " + role + L" " +
        scanner_detail::quote(module.getFullPathName().toWideCharPointer());
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.toWideCharPointer(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                        &startup.StartupInfo, &process))
        throw Error(ErrorCode::io, "Could not start the scanner");
    const Handle child(process.hProcess), thread(process.hThread);
    if (!AssignProcessToJobObject(job.value, child.value) || ResumeThread(thread.value) == DWORD(-1)) {
        TerminateProcess(child.value, 1);
        throw Error(ErrorCode::io, "Could not start the constrained scanner");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    std::string data;
    std::array<char, 4096> chunk{};
    for (;;) {
        if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Scan cancelled");
        if (std::chrono::steady_clock::now() > deadline) throw Error(ErrorCode::limit, "Scanner timed out after 12 seconds");
        DWORD available{};
        if (!PeekNamedPipe(input.value, nullptr, 0, nullptr, &available, nullptr))
            throw Error(ErrorCode::io, "Scanner output pipe failed");
        if (available) {
            DWORD read_count{};
            if (!ReadFile(input.value, chunk.data(), std::min(available, static_cast<DWORD>(chunk.size())), &read_count, nullptr))
                throw Error(ErrorCode::io, "Could not read scanner output");
            if (data.size() + read_count > max_output) throw Error(ErrorCode::limit, "Scanner output limit exceeded");
            data.append(chunk.data(), read_count);
        } else if (WaitForSingleObject(child.value, 10) == WAIT_OBJECT_0) {
            if (PeekNamedPipe(input.value, nullptr, 0, nullptr, &available, nullptr) && available) continue;
            DWORD code{};
            if (!GetExitCodeProcess(child.value, &code) || code != 0)
                throw Error(ErrorCode::invalid, "Scanner crashed or rejected the module");
            break;
        }
    }
    return juce::String::fromUTF8(data.data(), static_cast<int>(data.size()));
}
} // namespace kj::hosting
