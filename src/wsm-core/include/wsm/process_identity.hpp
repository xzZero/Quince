#pragma once
// Which processes run a given executable file, by file identity (dev and inode of
// <proc>/<pid>/exe), never by name: Quince's QEMU and a system qemu-system-x86_64 share a name.
#include <sys/stat.h>
#include <sys/types.h>

#include <filesystem>
#include <string>
#include <vector>

#include "wsm/paths.hpp"

namespace wsm::runtime {

// The QEMU this install runs, as /proc/<pid>/exe names it: the AppImage's real binary in runtime/bin (never the
// lib/quince/bin wrapper, which execs it), else the root's. Every QEMU identity check uses this (P8 A1 round 2).
inline std::filesystem::path runtime_qemu_executable(const std::filesystem::path& root) {
    if (auto f = wsm::core::bundled_file("runtime/bin", "qemu-system-x86_64"); !f.empty()) return f;
    return root / "runtime" / "reims-ctl" / "qemu" / "current" / "bin" / "qemu-system-x86_64";
}

// True when <proc>/<pid>/exe is the file `executable`. False when either cannot be read.
inline bool process_runs_executable(pid_t pid, const std::filesystem::path& executable,
                                    const std::filesystem::path& proc = "/proc") {
    struct stat want{}, got{};
    if (pid <= 0 || ::stat(executable.c_str(), &want) != 0) return false;
    const auto exe = proc / std::to_string(pid) / "exe";
    return ::stat(exe.c_str(), &got) == 0 && got.st_dev == want.st_dev && got.st_ino == want.st_ino;
}

// Pids of the running processes whose image is the file `executable` (this user's only).
inline std::vector<pid_t> processes_running_executable(const std::filesystem::path& executable,
                                                       const std::filesystem::path& proc = "/proc") {
    namespace fs = std::filesystem;
    std::vector<pid_t> pids;
    std::error_code ec;
    for (fs::directory_iterator it(proc, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.empty() || name.size() > 9 || name.find_first_not_of("0123456789") != std::string::npos) continue;
        const pid_t pid = static_cast<pid_t>(std::stol(name));
        if (process_runs_executable(pid, executable, proc)) pids.push_back(pid);
    }
    return pids;
}

} // namespace wsm::runtime
