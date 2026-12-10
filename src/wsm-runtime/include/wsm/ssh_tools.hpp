#pragma once
#include "wsm/vm_paths.hpp"
#include "wsm/product.hpp"

#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace wsm::runtime {
inline std::filesystem::path find_ssh_tool(const std::string& name, const std::vector<std::filesystem::path>& directories) {
    if (name != "ssh" && name != "scp" && name != "ssh-keygen") return {};
    for (const auto& directory : directories) {
        std::error_code ec;
        const auto file = directory / (name + ".exe");
        if (!directory.empty() && std::filesystem::is_regular_file(file, ec)) return std::filesystem::absolute(file);
    }
    return {};
}
// Only fixed locations (TD-33): PATH is never searched, so a folder early in PATH cannot put
// its own ssh.exe between WSMac and the guest.
inline std::vector<std::filesystem::path> ssh_tool_directories() {
    std::vector<std::filesystem::path> directories;
    wchar_t system[32768]{};
    if (GetSystemDirectoryW(system, 32768)) directories.emplace_back(std::filesystem::path(system) / "OpenSSH");
    for (auto variable : {L"ProgramW6432", L"ProgramFiles"}) {
        if (const auto value = _wgetenv(variable); value && *value) directories.emplace_back(std::filesystem::path(value) / "OpenSSH");
    }
    return directories;
}
// <system32>\<exe>, for Windows' own tools (tar.exe).
inline std::wstring system_tool(const wchar_t* exe) {
    wchar_t system[32768]{};
    const UINT n = GetSystemDirectoryW(system, 32768);
    return (std::filesystem::path(std::wstring(system, n)) / exe).wstring();
}
// 7-Zip's 7z.exe from its install folder (64-bit Program Files first); empty when absent.
inline std::filesystem::path seven_zip_exe() {
    for (auto variable : {L"ProgramW6432", L"ProgramFiles"}) {
        const auto value = _wgetenv(variable);
        if (!value || !*value) continue;
        const auto exe = std::filesystem::path(value) / "7-Zip" / "7z.exe";
        std::error_code ec;
        if (std::filesystem::is_regular_file(exe, ec)) return exe;
    }
    return {};
}
inline std::string ssh_tool_command(const std::string& name) {
    const auto file = find_ssh_tool(name, ssh_tool_directories());
    const auto utf8 = file.u8string();
    return "\"" + std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()) + "\"";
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
// OpenSSH reads an -o value like a config line and splits it at spaces, so the quotes must be
// inside the argument: argv gets UserKnownHostsFile="<path>" (the \" survive CreateProcess's
// argument parsing as literal quotes; a Windows path never ends in a backslash here).
inline std::string ssh_trust_options(const std::string& root) {
    return std::string(" -o StrictHostKeyChecking=accept-new -o \"UserKnownHostsFile=\\\"") + guest_known_hosts(root).string() +
           "\\\"\" -o HostKeyAlias=" + wsm::product::kGuestHostKeyAlias;
}
// A new disk has a new host key: called only before setup creates the runtime.
inline void forget_guest_host_key(const std::string& root) {
    std::error_code ec;
    std::filesystem::remove(guest_known_hosts(root), ec);
}
inline const char* ssh_tools_missing_message() {
    return "OpenSSH tools (ssh, scp and ssh-keygen) were not found. WSMac looks in Windows System32\\OpenSSH and Program Files\\OpenSSH. Install Windows' OpenSSH Client (Settings > System > Optional features), then try again. Your macOS disk is kept.";
}
}
