#pragma once
// The runtime's SSH forward (127.0.0.1:<port> -> macOS :22) lives in vm.toml ([network] ssh_port).
// It used to be 2222 everywhere; another program already listening on 2222 (a dev container,
// another VM, Docker, WSL port proxy, ...) made QEMU fail to start or WSM talk to the wrong server.
// Everything now reads the port from vm.toml, and RuntimeHost/Provisioner move it to a free port
// before starting the runtime when the configured one is taken.
#include "wsm/product.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/wsmac_config.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <string>
#include <vector>

namespace wsm::runtime {

inline constexpr int kDefaultSshPort = wsm::product::kSshDefaultPort;

// The instance's own folder (VmPaths::vm_dir: the recorded one for an instance outside vms/, L-810).
inline std::string runtime_vm_toml_path(const std::string& root, const std::string& vm = wsm::product::kVmName) {
    return (VmPaths{root, vm}.vm_dir() / "vm.toml").string();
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
    const auto bind_errno = [&](const sockaddr* a, socklen_t len) {   // 0 when the bind worked
        const int s = socket(a->sa_family, (udp ? SOCK_DGRAM : SOCK_STREAM) | SOCK_CLOEXEC, 0);
        if (s < 0) return errno;
        const int one = 1;
        // TCP: a TIME_WAIT port counts as free (QEMU's own listener sets SO_REUSEADDR too; a live listener still refuses the bind). Never UDP: there it would let the bind share a held port.
        if (!udp) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (a->sa_family == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
        const int e = bind(s, a, len) == 0 ? 0 : errno;
        close(s);
        return e;
    };
    sockaddr_in6 a6{};
    a6.sin6_family = AF_INET6;
    a6.sin6_port = htons(static_cast<uint16_t>(port));
    a6.sin6_addr = any ? in6addr_any : in6addr_loopback;
    if (const int e = bind_errno(reinterpret_cast<sockaddr*>(&a6), sizeof a6); e == EADDRINUSE || e == EACCES) return false;
    sockaddr_in a4{};
    a4.sin_family = AF_INET;
    a4.sin_port = htons(static_cast<uint16_t>(port));
    a4.sin_addr.s_addr = htonl(any ? INADDR_ANY : INADDR_LOOPBACK);
    return bind_errno(reinterpret_cast<sockaddr*>(&a4), sizeof a4) == 0;
}

inline bool tcp_port_free(int port) { return port_free(port); }

// A free loopback port for the SSH forward: the preferred one, 2322, then a WSMac range, then one
// the system hands out. 0 only if the system has no ports at all.
inline int pick_free_ssh_port(int preferred) {
    if (preferred > 0 && tcp_port_free(preferred)) return preferred;
    if (tcp_port_free(kDefaultSshPort)) return kDefaultSshPort;
    for (int p = wsm::product::kSshRangeFirst; p <= wsm::product::kSshRangeLast; ++p) if (tcp_port_free(p)) return p;
    int got = 0;
    if (const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); s >= 0) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(a);
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
            getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
            got = ntohs(a.sin_port);
        close(s);
    }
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

// The [network] ssh_port of every instance except vm's (H1: two instances never share one): the
// root's VM folders, and (P4 R1) every folder reims-ctl's registry names, where an instance
// imported in place keeps its vm.toml.
inline std::vector<int> other_instances_ssh_ports(const std::string& root, const VmPaths& vm) {
    std::vector<int> ports;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(root) / "runtime" / "reims-ctl" / "vms", ec))
        if (e.path().filename() != vm.name)
            if (const auto t = read_vm_toml(e.path() / "vm.toml"); t && t->ssh_port > 0) ports.push_back(t->ssh_port);
    for (const auto& [name, dir] : registry_vms(reims_registry_file()))
        if (name != vm.name)
            if (const auto t = read_vm_toml(dir / "vm.toml"); t && t->ssh_port > 0) ports.push_back(t->ssh_port);
    return ports;
}

// The default instance keeps P0's choice (2322 first). Another instance (a new one or an import,
// L-320) takes the first free port of WSMac's range that no other instance's vm.toml names, so two
// instances never share one (H1). Neither takes a TCP rule's host port.
inline int instance_ssh_port(const std::string& root, const VmPaths& vm) {
    std::vector<int> used = tcp_rule_ports();
    if (vm.is_default() && std::find(used.begin(), used.end(), kDefaultSshPort) == used.end())
        return pick_free_ssh_port(kDefaultSshPort);
    for (const int p : other_instances_ssh_ports(root, vm)) used.push_back(p);
    for (int p = wsm::product::kSshRangeFirst; p <= wsm::product::kSshRangeLast; ++p)
        if (std::find(used.begin(), used.end(), p) == used.end() && tcp_port_free(p)) return p;
    return pick_free_ssh_port(0);
}

} // namespace wsm::runtime
