#pragma once
// The system OpenSSH client (TD-33) and the options every guest ssh, scp and ssh-keygen call uses.
#include "wsm/vm_paths.hpp"
#include "wsm/product.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace wsm::runtime {
inline std::filesystem::path find_ssh_tool(const std::string& name, const std::vector<std::filesystem::path>& directories) {
    if (name != "ssh" && name != "scp" && name != "ssh-keygen") return {};
    for (const auto& directory : directories) {
        std::error_code ec;
        const auto file = directory / name;
        if (!directory.empty() && std::filesystem::is_regular_file(file, ec)) return std::filesystem::absolute(file);
    }
    return {};
}
// Only fixed locations (TD-33): PATH is never searched, so a folder early in PATH cannot put
// its own ssh between Quince and the guest.
inline std::vector<std::filesystem::path> ssh_tool_directories() { return {"/usr/bin"}; }
// /usr/bin/<name>, for the system's own tools (tar).
inline std::string system_tool(const char* name) { return std::string("/usr/bin/") + name; }
// 7-Zip from the distribution (p7zip's 7z, or 7zip's 7zz); empty when absent.
inline std::filesystem::path seven_zip_exe() {
    for (const char* exe : {"/usr/bin/7z", "/usr/bin/7zz"}) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(exe, ec)) return exe;
    }
    return {};
}
inline std::string ssh_tool_command(const std::string& name) {
    return "\"" + find_ssh_tool(name, ssh_tool_directories()).string() + "\"";
}
inline bool ssh_tools_available() {
    const auto directories = ssh_tool_directories();
    for (auto name : {"ssh", "scp", "ssh-keygen"}) if (find_ssh_tool(name, directories).empty()) return false;
    return true;
}
// The guest's SSH host key, pinned on first use (TD-12). The alias keeps one entry for every SSH
// port the runtime uses; the P2 CLI uses the same alias and file.
inline std::filesystem::path guest_known_hosts(const std::string& root) {
    return active_vm(root).guest_dir() / "known_hosts";
}
// ssh expands %-tokens in -i and UserKnownHostsFile paths, so a literal % is written as %%.
inline std::string ssh_percent_escape(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '%' ? std::string("%%") : std::string(1, c);
    return out;
}
// Each element is its own argv entry. OpenSSH still splits an -o value at spaces like a config
// line, so the quotes are inside the value: UserKnownHostsFile="<path>" survives a path with spaces.
// strict: the key must already be pinned (no accept-new).
inline std::vector<std::string> ssh_trust_args(const std::filesystem::path& known_hosts, bool strict) {
    return {"-o", std::string("StrictHostKeyChecking=") + (strict ? "yes" : "accept-new"),
            "-o", "UserKnownHostsFile=\"" + ssh_percent_escape(known_hosts.string()) + "\"",
            "-o", std::string("HostKeyAlias=") + wsm::product::kGuestHostKeyAlias,
            "-o", "HashKnownHosts=no", "-o", "GlobalKnownHostsFile=/dev/null",
            "-o", "CheckHostIP=no", "-o", "VerifyHostKeyDNS=no"};
}
// No user or system ssh_config (-F /dev/null), no agent, no forwarding, no multiplexing, no local
// commands: a poisoned ~/.ssh/config or an agent socket never reaches the guest connection.
inline std::vector<std::string> ssh_hardening_args() {
    std::vector<std::string> a = {"-F", "/dev/null"};
    for (const char* o : {"IdentitiesOnly=yes", "BatchMode=yes", "ForwardAgent=no", "ForwardX11=no",
                          "IdentityAgent=none", "ControlPath=none", "PermitLocalCommand=no",
                          "GSSAPIAuthentication=no", "ServerAliveInterval=10", "ServerAliveCountMax=3",
                          "ConnectTimeout=10", "LogLevel=ERROR"}) {
        a.push_back("-o");
        a.push_back(o);
    }
    return a;
}
// A new disk has a new host key: called only before setup creates the runtime.
inline void forget_guest_host_key(const std::string& root) {
    std::error_code ec;
    std::filesystem::remove(guest_known_hosts(root), ec);
}
inline const char* ssh_tools_missing_message() {
    return "OpenSSH client tools (ssh, scp, ssh-keygen) were not found in /usr/bin. Install them with: sudo apt install openssh-client. Your macOS disk is kept.";
}
}
