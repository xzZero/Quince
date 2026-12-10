#pragma once
// How host tools reach the guest's sshd (P2): the ssh.exe path, the guest key, the pinned host
// key file and the port, plus the ssh options and Windows command-line quoting for CreateProcessW.
#include "wsm/product.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace wsm::runtime {

struct GuestSsh {
    std::filesystem::path ssh_exe;      // empty: ssh.exe not found
    std::filesystem::path key;          // empty: no guest key
    std::filesystem::path known_hosts;  // pinned guest host key, under kGuestHostKeyAlias
    int port = wsm::product::kSshDefaultPort;
};

// known_hosts is P1 E3's pinned file; setup forgets it when the VM is re-created (TD-12).
inline GuestSsh guest_ssh_for_root(const std::string& root) {
    GuestSsh g;
    g.ssh_exe = find_ssh_tool("ssh", ssh_tool_directories());
    g.key = ssh_private_key_path(root);
    g.known_hosts = guest_known_hosts(root);
    g.port = runtime_ssh_port(root);
    return g;
}

// Every option is its own argv element, so nothing here is split by a shell. The known_hosts
// path is quoted inside its -o value (UserKnownHostsFile="<path>") because ssh splits that value
// on spaces; the same form as P1 E3's ssh_trust_options. ssh expands %-tokens in both paths, so a
// literal % is written as %%.
inline std::vector<std::wstring> guest_ssh_options(const GuestSsh& g) {
    const std::string alias = wsm::product::kGuestHostKeyAlias;
    const auto escape = [](const std::wstring& s) {
        std::wstring out;
        for (wchar_t c : s) out += c == L'%' ? std::wstring(L"%%") : std::wstring(1, c);
        return out;
    };
    return {L"-i", escape(g.key.wstring()), L"-p", std::to_wstring(g.port),
            L"-o", L"IdentitiesOnly=yes", L"-o", L"BatchMode=yes",
            L"-o", L"StrictHostKeyChecking=accept-new",
            L"-o", L"UserKnownHostsFile=\"" + escape(g.known_hosts.wstring()) + L"\"",
            L"-o", L"HostKeyAlias=" + std::wstring(alias.begin(), alias.end()),
            L"-o", L"ConnectTimeout=10", L"-o", L"ServerAliveInterval=10", L"-o", L"ServerAliveCountMax=3",
            L"-o", L"LogLevel=ERROR"};
}

// Joins argv so that CommandLineToArgvW (and the MSVC CRT) gives back the same strings.
// argv[0] is the program path, which cannot contain '"'.
inline std::wstring windows_command_line(const std::vector<std::wstring>& argv) {
    std::wstring line;
    for (size_t i = 0; i < argv.size(); ++i) {
        const std::wstring& a = argv[i];
        if (i) line += L' ';
        if (i == 0) { line += L'"' + a + L'"'; continue; }
        if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) { line += a; continue; }
        line += L'"';
        size_t backslashes = 0;
        for (wchar_t c : a) {
            if (c == L'\\') { ++backslashes; continue; }
            // Backslashes before a quote are doubled, and the quote is escaped.
            line.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
            backslashes = 0;
            line += c;
        }
        line.append(backslashes * 2, L'\\');  // before the closing quote
        line += L'"';
    }
    return line;
}

} // namespace wsm::runtime
