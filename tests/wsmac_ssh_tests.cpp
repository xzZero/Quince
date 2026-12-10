// SSH to the guest: pinned host key (TD-12).
#include "wsm/ssh_tools.hpp"

#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

static int run(const fs::path& base) {
    const std::string root = base.string();
    constexpr auto npos = std::string::npos;
    CHECK(guest_known_hosts(root) == base / "runtime" / "config" / "guest" / "known_hosts");
    const auto o = ssh_trust_options(root);
    CHECK(o.find("StrictHostKeyChecking=accept-new") != npos && o.find("HostKeyAlias=wsmac-guest") != npos);
    CHECK(o.find("-o \"UserKnownHostsFile=\\\"" + guest_known_hosts(root).string() + "\\\"\"") != npos);
    CHECK(o.find("=no") == npos && o.find("NUL") == npos);
    fs::create_directories(guest_known_hosts(root).parent_path());
    { std::ofstream(guest_known_hosts(root)) << "wsmac-guest ssh-ed25519 AAAA\n"; }
    forget_guest_host_key(root);
    CHECK(!fs::exists(guest_known_hosts(root)));
    forget_guest_host_key(root);   // nothing to forget: no error

    // OpenSSH splits an -o value at spaces unless the value itself holds the quotes, so the
    // argv element must be UserKnownHostsFile="<path>" with literal quotes (review item 3).
    const std::string spaced = (base / "with space").string();
    const std::wstring line = L"ssh.exe" + fs::path(ssh_trust_options(spaced)).wstring();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(line.c_str(), &argc);
    CHECK(argv != nullptr);
    std::wstring known;
    for (int i = 0; i < argc; ++i)
        if (std::wstring(argv[i]).rfind(L"UserKnownHostsFile=", 0) == 0) known = argv[i];
    LocalFree(argv);
    CHECK(known == L"UserKnownHostsFile=\"" + guest_known_hosts(spaced).wstring() + L"\"");

    // E5 (TD-33): tools come from fixed system locations, never from PATH.
    const fs::path evil = base / "evil";
    fs::create_directories(evil);
    { std::ofstream(evil / "ssh.exe") << ""; }
    SetEnvironmentVariableW(L"PATH", evil.c_str());
    _wputenv_s(L"PATH", evil.c_str());   // ssh_tool_directories reads the CRT copy
    for (const auto& d : ssh_tool_directories()) CHECK(d != evil);
    CHECK(find_ssh_tool("ssh", ssh_tool_directories()).parent_path() != evil);
    std::wstring tar = system_tool(L"tar.exe");
    for (auto& c : tar) c = static_cast<wchar_t>(towlower(c));
    CHECK(tar.find(L"\\system32\\tar.exe") != std::wstring::npos);
    const auto seven = seven_zip_exe();
    CHECK(seven.empty() || (seven.filename() == "7z.exe" && fs::exists(seven)));
    CHECK(std::string(ssh_tools_missing_message()).find("PATH") == std::string::npos);
    return 0;
}

int main() {
    const auto base = fs::temp_directory_path() / ("wsmac-ssh-tests-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_ssh_tests passed\n";
    return rc;
}
