#pragma once
// Who is listening on the API port? A client checks it before sending the API token: a program
// that took 127.0.0.1:<port> before quinced would otherwise receive the token (review item 9).
#include "wsm/paths.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/tcp_owner.hpp"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace wsm::core {

// True when process pid runs the file daemon_exe (dev and inode of /proc/<pid>/exe) and
// /proc/<pid> belongs to this process's user. A daemon_exe that is not absolute is never trusted:
// it would resolve against the working directory.
inline bool process_is_api_server(pid_t pid, const std::filesystem::path& daemon_exe) {
    struct stat st{};
    return daemon_exe.is_absolute() && wsm::runtime::process_runs_executable(pid, daemon_exe) &&
           ::stat(("/proc/" + std::to_string(pid)).c_str(), &st) == 0 && st.st_uid == ::geteuid();
}

// True when there is at least one pid and every one is the API server: a shared socket with any
// other holder fails closed.
inline bool all_api_servers(const std::vector<pid_t>& pids, const std::filesystem::path& daemon_exe) {
    return !pids.empty() &&
           std::all_of(pids.begin(), pids.end(), [&](pid_t p) { return process_is_api_server(p, daemon_exe); });
}

// True when the socket listening on 127.0.0.1:port is held only by processes running the file
// daemon_exe under this process's user.
inline bool verify_api_listener(const std::filesystem::path& daemon_exe, uint16_t port) {
    return all_api_servers(tcp_listener_owners(port), daemon_exe);
}

// quinced next to the calling executable (Quince installs its programs side by side); empty when
// /proc/self/exe cannot be read, which process_is_api_server never trusts.
inline std::filesystem::path sibling_daemon_exe() {
    const auto dir = exe_dir();
    return dir.empty() ? std::filesystem::path{} : dir / wsm::product::kDaemonExe;
}

// The program api::request sends the token to: this install's quinced. Tests point it at their
// own executable, which serves the API there.
inline std::filesystem::path& trusted_api_server() {
    static std::filesystem::path exe = sibling_daemon_exe();
    return exe;
}

} // namespace wsm::core
