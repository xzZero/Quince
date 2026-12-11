#pragma once
// Which process owns a loopback TCP endpoint (IPv4), from <proc>/net/tcp and <proc>/<pid>/fd.
// quinced uses it to tell a guest connection (made by QEMU's slirp for 10.0.2.2) from a host
// one; clients use it to check who listens on the API port before sending the token. Only this
// user's processes have readable fd dirs, so another user's socket has no owner (nullopt).
#include <dirent.h>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::core {

namespace detail {
// /proc/net/tcp prints the address as the in-memory u32, so 127.0.0.1 is 0100007F only on little-endian.
static_assert(std::endian::native == std::endian::little, "0100007F assumes a little-endian host");

inline std::string loopback_endpoint(uint16_t port) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0100007F:%04X", port);   // 127.0.0.1 as the kernel prints it
    return buf;
}

// Inode of the first <proc>/net/tcp row with this local and state (and remote, if given).
inline std::optional<std::string> tcp_inode(const std::filesystem::path& proc, const std::string& local,
                                            const std::string& remote, const std::string& state) {
    std::ifstream in(proc / "net" / "tcp");
    std::string line;
    std::getline(in, line);   // header
    while (std::getline(in, line)) {
        std::istringstream row(line);
        std::string sl, loc, rem, st, queues, timer, retr, uid, timeout, inode;
        if (!(row >> sl >> loc >> rem >> st >> queues >> timer >> retr >> uid >> timeout >> inode)) continue;
        if (loc == local && st == state && (remote.empty() || rem == remote) && inode != "0") return inode;
    }
    return std::nullopt;
}

// Every pid with an fd linking to socket:[inode] (a socket can be shared, e.g. inherited across
// fork); unreadable processes are skipped. Raw openat/readlinkat (about 2x faster than
// std::filesystem here): with thousands of fds this walk runs on every API call (P2-PROC). No
// uid prefilter: the kernel's own EACCES on <pid>/fd is the check, and it keeps every pid a
// CAP_SYS_PTRACE caller (root) can read.
inline std::vector<pid_t> socket_owners(const std::filesystem::path& proc, const std::string& inode) {
    const std::string target = "socket:[" + inode + "]";
    std::vector<pid_t> pids;
    const int proc_fd = ::open(proc.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    using Dir = std::unique_ptr<DIR, int (*)(DIR*)>;   // closedir on every exit, an exception too
    Dir proc_dir(proc_fd < 0 ? nullptr : ::fdopendir(proc_fd), &::closedir);
    if (!proc_dir) {
        if (proc_fd >= 0) ::close(proc_fd);
        return pids;
    }
    while (const dirent* e = ::readdir(proc_dir.get())) {
        const std::string_view name = e->d_name;
        if (name.empty() || name.size() > 9 || name.find_first_not_of("0123456789") != std::string_view::npos) continue;
        const int fd_fd = ::openat(proc_fd, (std::string(name) + "/fd").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        // Another process's, or one that just exited: skip it. Any other error (EMFILE, ENOTDIR...)
        // may hide an owner, so the scan fails closed: callers treat no owner as not trusted.
        if (fd_fd < 0 && errno != EACCES && errno != ENOENT && errno != ESRCH) return {};
        Dir fd_dir(fd_fd < 0 ? nullptr : ::fdopendir(fd_fd), &::closedir);
        if (!fd_dir) {
            if (fd_fd >= 0) ::close(fd_fd);
            continue;
        }
        while (const dirent* f = ::readdir(fd_dir.get())) {
            char link[64];   // longer than any socket:[<u64>]; a longer link fills it and cannot match
            const ssize_t n = ::readlinkat(fd_fd, f->d_name, link, sizeof link);
            if (n == static_cast<ssize_t>(target.size()) && target.compare(0, target.size(), link, n) == 0) {
                pids.push_back(static_cast<pid_t>(std::stol(std::string(name))));
                break;
            }
        }
    }
    return pids;
}

inline std::optional<pid_t> first(const std::vector<pid_t>& pids) {
    return pids.empty() ? std::nullopt : std::optional<pid_t>(pids.front());
}
} // namespace detail

// Owner pids of the ESTABLISHED endpoint 127.0.0.1:local_port whose remote end is
// 127.0.0.1:remote_port. Empty when there is no such connection or no owner is readable.
inline std::vector<pid_t> loopback_tcp_owners(uint16_t local_port, uint16_t remote_port,
                                              const std::filesystem::path& proc = "/proc") {
    if (!local_port || !remote_port) return {};
    const auto inode = detail::tcp_inode(proc, detail::loopback_endpoint(local_port), detail::loopback_endpoint(remote_port), "01");
    return inode ? detail::socket_owners(proc, *inode) : std::vector<pid_t>{};
}

// One owner pid of that endpoint (the first scanned); see loopback_tcp_owners for a shared socket.
inline std::optional<pid_t> loopback_tcp_owner(uint16_t local_port, uint16_t remote_port,
                                               const std::filesystem::path& proc = "/proc") {
    return detail::first(loopback_tcp_owners(local_port, remote_port, proc));
}

// Owner pids of the socket listening on 127.0.0.1:port, where the API listens; a listener on
// another address (0.0.0.0, a LAN address) is never taken for it. Empty if none is readable.
inline std::vector<pid_t> tcp_listener_owners(uint16_t port, const std::filesystem::path& proc = "/proc") {
    const auto inode = detail::tcp_inode(proc, detail::loopback_endpoint(port), "", "0A");
    return inode ? detail::socket_owners(proc, *inode) : std::vector<pid_t>{};
}

// One owner pid of that listener (the first scanned); see tcp_listener_owners for a shared socket.
inline std::optional<pid_t> tcp_listener_owner(uint16_t port, const std::filesystem::path& proc = "/proc") {
    return detail::first(tcp_listener_owners(port, proc));
}

} // namespace wsm::core
