#pragma once
#include "wsm/api_listener.hpp"

#include <windows.h>
#include <tlhelp32.h>
#include <filesystem>
#include <string>
#include <vector>
namespace wsm::runtime {
using wsm::core::same_executable_file;      // moved to wsm-core for verify_api_listener
using wsm::core::process_runs_executable;
// The QEMU this install runs. WSM runs its own qemu-system-x86_64.exe beside WSMac, so the runtime
// must be found by file identity, never by image name alone.
inline std::filesystem::path runtime_qemu_executable(const std::filesystem::path& root) {
    return root / "runtime" / "reims-ctl" / "qemu" / "current" / "bin" / "qemu-system-x86_64.exe";
}
// Pids of the running processes whose image is the file `executable`.
inline std::vector<DWORD> processes_running_executable(const std::filesystem::path& executable) {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
    const std::wstring name = executable.filename().wstring();
    if (Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, name.c_str()) == 0 && process_runs_executable(pe.th32ProcessID, executable))
            pids.push_back(pe.th32ProcessID);
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return pids;
}
}
