#pragma once
// One process per lock file (TD-11): an flock held for the object's lifetime, which the kernel
// drops when the process dies. Plus the daemon's stop signals (TD-14).
#include "wsm/secret_file.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>

namespace wsm::core {

class SingleInstance {
public:
    // The lock dir is made 0700; the lock file is opened without following a symlink. A failed
    // open or lock is "not acquired" (a planted symlink must not make the daemon run twice).
    explicit SingleInstance(const std::filesystem::path& lock_file) {
        if (!ensure_private_dir(lock_file.parent_path())) return;
        fd_ = secret_detail::open_retry(lock_file.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd_ < 0) return;
        acquired_ = ::flock(fd_, LOCK_EX | LOCK_NB) == 0;
        if (!acquired_) { ::close(fd_); fd_ = -1; }
    }
    ~SingleInstance() {
        if (fd_ >= 0) ::close(fd_);
    }
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool acquired() const { return acquired_; }

private:
    int fd_ = -1;
    bool acquired_ = false;
};

// L-326: what a Manager start does. Run = go on; Activate = bring the running Manager to the
// front and exit; Wait = Quince is quitting, check again soon; GiveUp = quit still running at the limit.
enum class ManagerStart { Run, Wait, GiveUp, Activate };

inline ManagerStart manager_start_action(bool acquired, bool quitting, uint32_t waited_ms, uint32_t limit_ms) {
    // While quitting, even a free lock means wait: quinced is still up and about to exit.
    if (quitting) return waited_ms >= limit_ms ? ManagerStart::GiveUp : ManagerStart::Wait;
    return acquired ? ManagerStart::Run : ManagerStart::Activate;
}

// $XDG_RUNTIME_DIR/quince as a private dir (same checks as E4's runtime_socket_dir); "" when
// XDG_RUNTIME_DIR is unset, relative, not ours, or group/other-writable. Never a /tmp fallback.
inline std::filesystem::path runtime_dir() {
    const char* x = std::getenv("XDG_RUNTIME_DIR");
    if (!x || !std::filesystem::path(x).is_absolute()) return {};
    struct stat st{};
    if (::stat(x, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 022)) return {};
    const auto dir = std::filesystem::path(x) / "quince";
    return ensure_private_dir(dir) ? dir : std::filesystem::path{};
}

// Blocks SIGTERM, SIGINT and SIGHUP in this thread and every thread started after it. Call first in main.
inline void block_stop_signals() {
    sigset_t set;
    sigemptyset(&set);
    for (int s : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&set, s);
    ::pthread_sigmask(SIG_BLOCK, &set, nullptr);
}

// The stop signal number that arrived within `timeout`, 0 on timeout. Needs block_stop_signals().
// An EINTR (another signal handled) waits again for the time left.
inline int wait_for_stop_signal(std::chrono::milliseconds timeout) {
    sigset_t set;
    sigemptyset(&set);
    for (int s : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&set, s);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto left = std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   deadline - std::chrono::steady_clock::now()).count());
        timespec ts{static_cast<time_t>(left / 1000), static_cast<long>(left % 1000) * 1000000L};
        const int s = ::sigtimedwait(&set, nullptr, &ts);
        if (s > 0) return s;
        if (errno != EINTR || left == 0) return 0;   // EAGAIN: timeout
    }
}

} // namespace wsm::core
