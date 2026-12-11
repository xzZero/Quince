#pragma once
// Which process owns a loopback TCP endpoint (IPv4), from <proc>/net/tcp and <proc>/<pid>/fd.
// quinced uses it to tell a guest connection (made by QEMU's slirp for 10.0.2.2) from a host
// one; clients use it to check who listens on the API port before sending the token. Only this
// user's processes have readable fd dirs, so another user's socket has no owner (nullopt).
#include <sys/types.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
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
// fork); unreadable processes are skipped.
inline std::vector<pid_t> socket_owners(const std::filesystem::path& proc, const std::string& inode) {
    namespace fs = std::filesystem;
    const std::string target = "socket:[" + inode + "]";
    std::vector<pid_t> pids;
    std::error_code ec;
    for (fs::directory_iterator it(proc, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.empty() || name.size() > 9 || name.find_first_not_of("0123456789") != std::string::npos) continue;
        std::error_code fd_ec;
        for (fs::directory_iterator fd(it->path() / "fd", fd_ec), fd_end; !fd_ec && fd != fd_end; fd.increment(fd_ec)) {
            std::error_code link_ec;
            if (fs::read_symlink(fd->path(), link_ec).string() == target && !link_ec) {
                pids.push_back(static_cast<pid_t>(std::stol(name)));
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
