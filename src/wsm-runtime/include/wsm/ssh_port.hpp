#pragma once
// The runtime's SSH forward (127.0.0.1:<port> -> macOS :22) lives in vm.toml ([network] ssh_port).
// It used to be 2222 everywhere; another program already listening on 2222 (a dev container,
// another VM, Docker, WSL port proxy, ...) made QEMU fail to start or WSM talk to the wrong server.
// Everything now reads the port from vm.toml, and RuntimeHost/Provisioner move it to a free port
// before starting the runtime when the configured one is taken.
#include <winsock2.h>
#include "wsm/product.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/wsmac_config.hpp"
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace wsm::runtime {

inline constexpr int kDefaultSshPort = wsm::product::kSshDefaultPort;

inline std::string runtime_vm_toml_path(const std::string& root, const std::string& vm = wsm::product::kVmName) {
    return root + "\\runtime\\reims-ctl\\vms\\" + vm + "\\vm.toml";
}

// [network] ssh_port from vm.toml; 2322 when the file or key is missing. No `vm`: the active
// instance (wsmacd's selection; in wsmac, the one wsmacd reported running), else the default.
inline int runtime_ssh_port(const std::string& root, const std::string& vm = {}) {
    const auto t = read_vm_toml(runtime_vm_toml_path(root, vm.empty() ? active_instance(root) : vm));
    return t && t->ssh_port > 0 ? t->ssh_port : kDefaultSshPort;
}

// True when nothing listens on 127.0.0.1:<port> or [::1]:<port> (and nothing holds it
// exclusively). L-214: a host service on [::1] only must count as busy, or the forwarder takes
// 127.0.0.1:<port> and IPv4 clients reach the guest instead. A host without IPv6 loopback (the
// bind fails for any other reason than "in use" or "access denied") counts as free there.
// udp: the same for UDP sockets. any: the wildcard addresses (0.0.0.0, [::]) instead of loopback.
inline bool port_free(int port, bool udp = false, bool any = false) {
    const int type = udp ? SOCK_DGRAM : SOCK_STREAM, proto = udp ? IPPROTO_UDP : IPPROTO_TCP;
    WSADATA wsa6{};
    const bool started6 = WSAStartup(MAKEWORD(2, 2), &wsa6) == 0;
    bool v6_busy = false;
    if (SOCKET s = socket(AF_INET6, type, proto); s != INVALID_SOCKET) {
        BOOL excl = TRUE;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_port = htons(static_cast<u_short>(port));
        a.sin6_addr = any ? in6addr_any : in6addr_loopback;
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            const int err = WSAGetLastError();
            v6_busy = err == WSAEADDRINUSE || err == WSAEACCES;
        }
        closesocket(s);
    }
    if (started6) WSACleanup();
    if (v6_busy) return false;
    WSADATA wsa{};
    const bool started = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    SOCKET s = socket(AF_INET, type, proto);
    bool free_port = false;
    if (s != INVALID_SOCKET) {
        BOOL excl = TRUE;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<u_short>(port));
        inet_pton(AF_INET, any ? "0.0.0.0" : "127.0.0.1", &a.sin_addr);
        free_port = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
        closesocket(s);
    }
    if (started) WSACleanup();
    return free_port;
}

inline bool tcp_port_free(int port) { return port_free(port); }

// A free loopback port for the SSH forward: the preferred one, 2322, then a WSMac range, then one
// the system hands out. 0 only if the system has no ports at all.
inline int pick_free_ssh_port(int preferred) {
    if (preferred > 0 && tcp_port_free(preferred)) return preferred;
    if (tcp_port_free(kDefaultSshPort)) return kDefaultSshPort;
    for (int p = wsm::product::kSshRangeFirst; p <= wsm::product::kSshRangeLast; ++p) if (tcp_port_free(p)) return p;
    WSADATA wsa{};
    const bool started = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    int got = 0;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        int len = sizeof(a);
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
            getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
            got = ntohs(a.sin_port);
        closesocket(s);
    }
    if (started) WSACleanup();
    return got;
}

// The [ports] TCP rules' host ports. They are bound only while a QEMU runs, so the probe can't see
// them; a rule on an instance's SSH port would take over its SSH forward (GL1).
inline std::vector<int> tcp_rule_ports() {
    std::vector<int> ports;
    for (const auto& r : load_wsmac_config(wsmac_config_path()).port_rules)
        if (!r.udp) ports.push_back(r.host_port);
    return ports;
}

// The default instance keeps P0's choice (2322 first). Another instance (a new one or an import,
// L-320) takes the first free port of WSMac's range that no other instance's vm.toml names, so two
// instances never share one (H1). Neither takes a TCP rule's host port.
inline int instance_ssh_port(const std::string& root, const VmPaths& vm) {
    std::vector<int> used = tcp_rule_ports();
    if (vm.is_default() && std::find(used.begin(), used.end(), kDefaultSshPort) == used.end())
        return pick_free_ssh_port(kDefaultSshPort);
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(root) / "runtime" / "reims-ctl" / "vms", ec))
        if (e.path().filename() != vm.name)
            if (const auto t = read_vm_toml(e.path() / "vm.toml"); t && t->ssh_port > 0) used.push_back(t->ssh_port);
    for (int p = wsm::product::kSshRangeFirst; p <= wsm::product::kSshRangeLast; ++p)
        if (std::find(used.begin(), used.end(), p) == used.end() && tcp_port_free(p)) return p;
    return pick_free_ssh_port(0);
}

} // namespace wsm::runtime
