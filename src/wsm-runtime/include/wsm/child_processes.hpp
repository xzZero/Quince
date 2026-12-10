#pragma once
#include <windows.h>
#include <mutex>
#include <vector>

namespace wsm::runtime {
// Explicitly enabled by wsmd. Children survive a daemon hot-swap; only the user's
// Quit WSM action terminates the job. Other WSM installations never join it.
inline std::mutex children_mutex;
inline HANDLE children_job = nullptr;
inline bool children_closing = false;
inline bool initialize_child_processes() {
    std::lock_guard<std::mutex> lock(children_mutex);
    if (!children_job) children_job = CreateJobObjectW(nullptr, nullptr);
    return children_job != nullptr;
}
namespace detail {
// children_mutex must be held.
inline BOOL create_owned_locked(LPCSTR app, LPSTR line, LPSECURITY_ATTRIBUTES process_security,
    LPSECURITY_ATTRIBUTES thread_security, BOOL inherit, DWORD flags, LPVOID environment,
    LPCSTR directory, LPSTARTUPINFOA startup, LPPROCESS_INFORMATION process) {
    if (children_closing) { SetLastError(ERROR_SHUTDOWN_IN_PROGRESS); return FALSE; }
    if (!children_job) return CreateProcessA(app, line, process_security, thread_security, inherit,
                                             flags, environment, directory, startup, process);
    if (!CreateProcessA(app, line, process_security, thread_security, inherit, flags | CREATE_SUSPENDED,
                        environment, directory, startup, process)) return FALSE;
    if (!AssignProcessToJobObject(children_job, process->hProcess)) {
        const auto error = GetLastError();
        TerminateProcess(process->hProcess, 1);
        CloseHandle(process->hThread); CloseHandle(process->hProcess);
        *process = {}; SetLastError(error); return FALSE;
    }
    if (!(flags & CREATE_SUSPENDED)) ResumeThread(process->hThread);
    return TRUE;
}
} // namespace detail
inline BOOL create_owned_process_a(LPCSTR app, LPSTR line, LPSECURITY_ATTRIBUTES process_security,
    LPSECURITY_ATTRIBUTES thread_security, BOOL inherit, DWORD flags, LPVOID environment,
    LPCSTR directory, LPSTARTUPINFOA startup, LPPROCESS_INFORMATION process) {
    std::lock_guard<std::mutex> lock(children_mutex);
    return detail::create_owned_locked(app, line, process_security, thread_security, inherit, flags, environment,
                                       directory, startup, process);
}
// Like create_owned_process_a, but the child inherits only `handles` (PROC_THREAD_ATTRIBUTE_HANDLE_LIST).
// They are made inheritable only for this call, under the lock every owned spawn takes, so no
// other owned child can inherit them either. They are left non-inheritable afterwards.
inline BOOL create_owned_process_inheriting_a(LPSTR line, DWORD flags, LPCSTR directory, const STARTUPINFOA& startup,
                                              std::vector<HANDLE> handles, LPPROCESS_INFORMATION process) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> buffer(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    if (handles.empty() || !InitializeProcThreadAttributeList(list, 1, 0, &size)) return FALSE;
    BOOL ok = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                        handles.size() * sizeof(HANDLE), nullptr, nullptr);
    if (ok) {
        STARTUPINFOEXA ex{};
        ex.StartupInfo = startup;
        ex.StartupInfo.cb = sizeof(ex);
        ex.lpAttributeList = list;
        std::lock_guard<std::mutex> lock(children_mutex);
        for (HANDLE h : handles) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        ok = detail::create_owned_locked(nullptr, line, nullptr, nullptr, TRUE, flags | EXTENDED_STARTUPINFO_PRESENT,
                                         nullptr, directory, &ex.StartupInfo, process);
        const DWORD error = GetLastError();
        for (HANDLE h : handles) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
        SetLastError(error);
    }
    DeleteProcThreadAttributeList(list);
    return ok;
}
inline void stop_child_processes() {
    std::lock_guard<std::mutex> lock(children_mutex);
    children_closing = true;
    if (children_job) TerminateJobObject(children_job, 0);
}
}
