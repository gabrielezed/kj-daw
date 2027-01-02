#pragma once

#include <kj/foundation.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef small
#undef small
#endif
#ifdef read
#undef read
#endif
#ifdef open
#undef open
#endif
#ifdef write
#undef write
#endif
#ifdef close
#undef close
#endif
#include <span>
#include <vector>

namespace kj::hosting {
inline constexpr SIZE_T child_commit_limit = SIZE_T{768} * 1024 * 1024;

struct ProcessAttributes {
    explicit ProcessAttributes(std::span<HANDLE> handles) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage.resize(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes))
            throw Error(ErrorCode::io, "Could not initialize child process attributes");
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       handles.size_bytes(), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            throw Error(ErrorCode::io, "Could not restrict child handle inheritance");
        }
    }
    ~ProcessAttributes() { DeleteProcThreadAttributeList(list); }
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
};

inline void constrain_job(HANDLE job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = child_commit_limit;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        throw Error(ErrorCode::io, "Could not constrain the child process");
}
} // namespace kj::hosting
