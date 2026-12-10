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

// True when nothing listens on 127.0.0.1:<port> (and nothing holds it exclusively).
inline bool tcp_port_free(int port) {
    WSADATA wsa{};
    const bool started = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool free_port = false;
    if (s != INVALID_SOCKET) {
        BOOL excl = TRUE;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<u_short>(port));
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        free_port = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
        closesocket(s);
    }
    if (started) WSACleanup();
    return free_port;
}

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

// The default instance keeps P0's choice (2322 first). Another instance (a new one or an import,
// L-320) takes the first free port of WSMac's range that no other instance's vm.toml names, so two
// instances never share one (H1).
inline int instance_ssh_port(const std::string& root, const VmPaths& vm) {
    if (vm.is_default()) return pick_free_ssh_port(kDefaultSshPort);
    std::vector<int> used;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(root) / "runtime" / "reims-ctl" / "vms", ec))
        if (e.path().filename() != vm.name)
            if (const auto t = read_vm_toml(e.path() / "vm.toml"); t && t->ssh_port > 0) used.push_back(t->ssh_port);
    for (int p = wsm::product::kSshRangeFirst; p <= wsm::product::kSshRangeLast; ++p)
        if (std::find(used.begin(), used.end(), p) == used.end() && tcp_port_free(p)) return p;
    return pick_free_ssh_port(0);
}

} // namespace wsm::runtime
