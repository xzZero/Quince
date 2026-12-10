#pragma once
// Which process owns a TCP endpoint on this PC (IPv4), from the system's connection table.
// wsmacd uses it to tell a guest connection (made by QEMU's slirp for 10.0.2.2) from a host
// one; clients use it to check who listens on the API port before sending the token.
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tcpmib.h>

#include <cstdint>
#include <optional>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace wsm::core {

namespace detail {
inline std::vector<unsigned char> tcp_table() {
    std::vector<unsigned char> buf;
    DWORD size = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {   // the table can grow between the two calls
        const DWORD rc = GetExtendedTcpTable(buf.empty() ? nullptr : buf.data(), &size, FALSE, AF_INET,
                                             TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc == NO_ERROR) return buf;
        if (rc != ERROR_INSUFFICIENT_BUFFER) break;
        buf.resize(size + 4096);
        size = static_cast<DWORD>(buf.size());
    }
    return {};
}
inline bool loopback(DWORD addr) { return (ntohl(addr) >> 24) == 127; }
} // namespace detail

// Owner pid of the connected endpoint 127.x:local_port whose remote end is 127.x:remote_port.
// nullopt when there is no such connection (or the table cannot be read).
inline std::optional<DWORD> loopback_tcp_owner(uint16_t local_port, uint16_t remote_port) {
    if (!local_port || !remote_port) return std::nullopt;
    const auto buf = detail::tcp_table();
    if (buf.empty()) return std::nullopt;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& row = table->table[i];
        if (row.dwState == MIB_TCP_STATE_LISTEN) continue;
        if (ntohs(static_cast<u_short>(row.dwLocalPort)) == local_port &&
            ntohs(static_cast<u_short>(row.dwRemotePort)) == remote_port &&
            detail::loopback(row.dwLocalAddr) && detail::loopback(row.dwRemoteAddr))
            return row.dwOwningPid;
    }
    return std::nullopt;
}

// Owner pid of the socket listening on 127.0.0.1:port, where the API listens; a listener on
// another address (0.0.0.0, a LAN address) is never taken for it. nullopt if none.
inline std::optional<DWORD> tcp_listener_owner(uint16_t port) {
    const auto buf = detail::tcp_table();
    if (buf.empty()) return std::nullopt;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& row = table->table[i];
        if (row.dwState == MIB_TCP_STATE_LISTEN && ntohs(static_cast<u_short>(row.dwLocalPort)) == port &&
            row.dwLocalAddr == htonl(INADDR_LOOPBACK))
            return row.dwOwningPid;
    }
    return std::nullopt;
}

} // namespace wsm::core
