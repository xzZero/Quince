// wsmac.exe: the WSL-style command line for the macOS guest (P2).
#include "wsmac/cli.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/keychain.hpp"
#include "wsm/wsmac_config.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace {

using wsmac::Verb;

// A cold macOS boot to sshd took minutes on the test host (L-219); allow slow disks.
constexpr uint32_t kGuestBootMs = 10 * 60 * 1000;

std::wstring exe_dir() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return std::filesystem::path(buf).parent_path().wstring();
}

std::optional<std::wstring> env_var(const std::wstring& name) {
    const DWORD n = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring value(n, L'\0');
    value.resize(GetEnvironmentVariableW(name.c_str(), value.data(), n));
    return value;
}

std::string random_run_id() {
    unsigned char bytes[8];
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string id;
    for (unsigned char b : bytes) { id += kHex[b >> 4]; id += kHex[b & 15]; }
    return id;
}

// The shares macOS sees, read from the data root (owner's policy); none while sharing is off.
// With [automount] enabled = false, C2 makes no /Volumes links, so nothing is mapped either.
std::vector<wsm::runtime::Share> current_shares(const std::string& root) {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(root) / "runtime" / "config" / "share-off", ec)) return {};
    if (!wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).automount_enabled) return {};
    return wsm::runtime::effective_shares(wsm::runtime::load_shares(root));
}

// Run and Shell: wake the runtime, then run the command over ssh.exe. 255 = guest not reachable.
int run_guest(const wsmac::Options& o, const std::string& root, const std::string& token) {
    const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000);   // a job since P1 C3
    if (!start || !start->is_object() || !start->value("ok", false)) {
        std::cerr << "wsmac: the macOS runtime didn't start: "
                  << (start && start->is_object() && start->contains("error") && (*start)["error"].is_string()
                          ? (*start)["error"].get<std::string>()
                          : std::string("WSMac's service did not answer"))
                  << "\n";
        return 255;
    }
    uint16_t ssh_port = 0;
    if (!wsmac::wait_for_guest(token, wsm::core::api_port(), kGuestBootMs, &ssh_port)) {
        std::cerr << "wsmac: the macOS guest did not answer within " << kGuestBootMs / 60000 << " minutes.\n";
        return 255;
    }
    auto g = wsm::runtime::guest_ssh_for_root(root);   // the instance wsmacd runs (wait_for_guest)
    if (ssh_port) g.port = ssh_port;
    if (g.ssh_exe.empty()) { std::cerr << "wsmac: " << wsm::runtime::ssh_tools_missing_message() << "\n"; return 255; }
    if (g.key.empty()) { std::cerr << "wsmac: the guest SSH key is missing. Finish WSMac setup first.\n"; return 255; }
    std::error_code ec;
    std::filesystem::create_directories(g.known_hosts.parent_path(), ec);

    wsmac::RemoteSpec spec;
    spec.run_id = random_run_id();
    const auto shares = current_shares(root);
    {   // C3
        std::wstring here(32768, L'\0');
        here.resize(GetCurrentDirectoryW(static_cast<DWORD>(here.size()), here.data()));
        spec.guest_cwd = wsmac::resolve_guest_cwd(o, here, shares, std::cerr);
    }
    const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
    spec.user = o.user;
    if (!spec.user) {
        for (const auto& w : cfg.warnings) std::cerr << "wsmac: .wsmacconfig: " << w << "\n";
        if (cfg.user_default != "wsm") spec.user = cfg.user_default;   // wsm is the ssh login user
    }
    spec.exec = o.exec;
    // Exported after the wrapper's LANG default, so WSMACENV can override LANG.
    spec.env = wsmac::wsmacenv_vars(env_var(L"WSMACENV").value_or(L""), env_var, shares, std::cerr);
    // The proxy ([proxy] in .wsmacconfig, the Windows proxy by default; P4 E2's design). A name
    // WSMACENV already sets keeps WSMACENV's value.
    for (auto& [name, value] : wsm::runtime::proxy_env(
             wsm::runtime::effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, wsm::runtime::read_host_proxy)))
        if (std::none_of(spec.env.begin(), spec.env.end(), [&](const auto& e) { return e.first == name; }))
            spec.env.emplace_back(name, value);
    for (const auto& w : o.args) spec.words.push_back(wsmac::to_utf8(w));
    // The command words are argv's last words; a split that disagrees with the CRT's is not used.
    if (const auto quoted = wsmac::quoted_words(GetCommandLineW());
        quoted.size() == static_cast<size_t>(__argc) && quoted.size() >= spec.words.size())
        spec.quoted.assign(quoted.end() - static_cast<std::ptrdiff_t>(spec.words.size()), quoted.end());
    std::string remote;
    try {
        remote = wsmac::build_remote_command(spec);
    } catch (const std::invalid_argument& e) {
        std::cerr << "wsmac: " << e.what() << "\n";
        return 2;
    }
    DWORD mode = 0;
    const auto session_mode = wsmac::choose_mode(GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != FALSE,
                                                 GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) != FALSE);
    const wsmac::Heartbeat keep_awake(token, wsm::core::api_port());
    return wsmac::run_session(g, session_mode, remote, spec.run_id, wsmac::process_std_handles(),
                              [&token] { return wsmac::guest_still_running(token, wsm::core::api_port()); });
}

// --install: Ctrl+C cancels setup (run_install posts /api/setup/cancel and exits 130).
std::atomic<bool> g_install_cancelled{false};
BOOL WINAPI install_ctrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    g_install_cancelled = true;
    return TRUE;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    const auto parsed = wsmac::parse_args(std::vector<std::wstring>(argv + 1, argv + argc));
    if (!parsed.error.empty()) {
        std::cerr << "wsmac: " << parsed.error << "\nRun 'wsmac --help' for usage.\n";
        return 2;
    }
    const Verb verb = parsed.opt.verb;
    const bool guest = verb == Verb::Run || verb == Verb::Shell;
    const bool proxy = verb == Verb::SshProxy;   // ssh's ProxyCommand: exit 255 like ssh on failure
    const bool install = verb == Verb::Install;
    // Exit 3 before anything starts: the licence must be accepted on the command line.
    if (install && !parsed.opt.accept_license) return wsmac::run_install(parsed.opt, {}, wsm::core::api_port(), std::cout, std::cerr);
    const std::string root = wsm::core::resolve_wsm_root();
    if (verb == Verb::Quit) {
        // P5 Q1: never starts the service it is asked to stop; only this install's wsmacd counts
        // (the same full-path check as the tray code, never an image-name match).
        const auto daemon_running = [] {
            const auto exe = wsm::core::sibling_daemon_exe();
            bool found = false;
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if (snap == INVALID_HANDLE_VALUE) return false;
            PROCESSENTRY32W pe{sizeof(pe)};
            for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
                found = _wcsicmp(pe.szExeFile, wsm::product::kDaemonExe) == 0 && wsm::core::process_runs_executable(pe.th32ProcessID, exe);
            CloseHandle(snap);
            return found;
        };
        if (!daemon_running()) { std::cout << "WSMac is not running.\n"; return 0; }
        const auto t = wsm::core::read_api_token(root);
        if (!t) { std::cerr << "wsmac: can't read WSMac's API token.\n"; return 1; }
        return wsmac::run_quit(*t, wsm::core::api_port(), std::cout, std::cerr, daemon_running);
    }
    std::string token;
    if (guest || proxy || install || verb == Verb::Status || verb == Verb::Shutdown || verb == Verb::Terminate ||
        verb == Verb::List || verb == Verb::SetDefault || verb == Verb::Unregister || verb == Verb::Export ||
        verb == Verb::Import || verb == Verb::ImportInPlace || verb == Verb::Repair || verb == Verb::FileAccess ||
        verb == Verb::MoveStorage || verb == Verb::ResizeDisk || verb == Verb::SetResources || verb == Verb::Devtools ||
        verb == Verb::XcodeInstall || verb == Verb::KeychainImport || verb == Verb::KeychainUnlock || verb == Verb::Snapshot ||
        verb == Verb::Restore || verb == Verb::SnapshotDelete || verb == Verb::Clone) {
        if (const std::string why = wsm::api::ensure_service(exe_dir(), wsm::core::api_port()); !why.empty()) {
            std::cerr << "wsmac: " << why << "\n";
            return guest || proxy || install ? 255 : 1;
        }
        // wsmacd writes the token on its first start: wait for it, at most 5 s.
        for (int i = 0; i < 50 && token.empty(); ++i) {
            if (auto t = wsm::core::read_api_token(root)) token = *t;
            else Sleep(100);
        }
        if (token.empty()) {
            std::cerr << "wsmac: can't read WSMac's API token.\n";
            return guest || proxy || install ? 255 : 1;
        }
    } else if (verb == Verb::Version) {
        // Best effort; api::request sends it only to this install's wsmacd (P1's per-connection check).
        if (auto t = wsm::core::read_api_token(root)) token = *t;
    }
    if (guest) return run_guest(parsed.opt, root, token);
    if (install) {
        SetConsoleCtrlHandler(nullptr, FALSE);   // L-227: Ctrl+C cancels the install, also from Git Bash
        SetConsoleCtrlHandler(install_ctrl, TRUE);
        return wsmac::run_install(parsed.opt, token, wsm::core::api_port(), std::cout, std::cerr, &g_install_cancelled);
    }
    if (proxy) {
        // F2: ssh -> stdin/stdout -> the guest sshd. The port is read per connection (it can move).
        const auto ssh_port = wsmac::ssh_proxy_port(parsed.opt.instance, token, wsm::core::api_port(), kGuestBootMs, std::cerr);
        if (!ssh_port) return 255;
        wsmac::Heartbeat hb(token, wsm::core::api_port());
        return wsmac::relay_ssh(GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), *ssh_port);
    }
    if (verb == Verb::FileAccess) {
        // The probe and the System Settings pane need macOS running and its desktop up.
        const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000);
        if (!start || !start->is_object() || !start->value("ok", false) ||
            !wsmac::wait_for_guest(token, wsm::core::api_port(), kGuestBootMs)) {
            std::cerr << "wsmac: the macOS runtime didn't start.\n";
            return 1;
        }
        const wsmac::Heartbeat keep_awake(token, wsm::core::api_port());
        return wsmac::run_file_access(parsed.opt, token, wsm::core::api_port(), std::cout, std::cerr);
    }
    if (verb == Verb::KeychainImport || verb == Verb::KeychainUnlock) {
        // P4 K1: an identity's password from the console without echo, or the first line of a
        // redirected stdin; never from the command line.
        wsmac::Options o = parsed.opt;
        if (verb == Verb::KeychainImport) {
            const auto kind = wsm::runtime::keychain_item_kind(std::filesystem::path(o.args.at(0)));
            if (!kind) { std::cerr << "wsmac: give a .p12, .pfx, .mobileprovision or .provisionprofile file.\n"; return 2; }
            if (*kind == wsm::runtime::KeychainItem::Identity) {
                HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
                DWORD mode = 0;
                if (GetConsoleMode(in, &mode)) {
                    std::cerr << "Password for " << wsmac::to_utf8(o.args[0]) << ": " << std::flush;
                    SetConsoleMode(in, mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT));
                    std::wstring line(1024, L'\0');
                    DWORD got = 0;
                    ReadConsoleW(in, line.data(), static_cast<DWORD>(line.size()), &got, nullptr);
                    SetConsoleMode(in, mode);
                    std::cerr << "\n";
                    line.resize(got);
                    while (!line.empty() && (line.back() == L'\n' || line.back() == L'\r')) line.pop_back();
                    o.password = wsmac::to_utf8(line);
                    SecureZeroMemory(line.data(), line.size() * sizeof(wchar_t));
                } else {
                    std::getline(std::cin, o.password);
                    if (!o.password.empty() && o.password.back() == '\r') o.password.pop_back();
                }
            }
        }
        const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000);
        if (!start || !start->is_object() || !start->value("ok", false) ||
            !wsmac::wait_for_guest(token, wsm::core::api_port(), kGuestBootMs)) {
            std::cerr << "wsmac: the macOS runtime didn't start.\n";
            return 255;
        }
        const wsmac::Heartbeat keep_awake(token, wsm::core::api_port());
        return wsmac::run_control(o, token, wsm::core::api_port(), std::cout, std::cerr);
    }
    if (verb == Verb::Devtools) {
        const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000);
        if (!start || !start->is_object() || !start->value("ok", false)) {
            std::cerr << "wsmac: the macOS runtime didn't start.\n";
            return 255;
        }
        return wsmac::run_devtools(token, wsm::core::api_port(), std::cout, std::cerr, kGuestBootMs);
    }
    if (verb == Verb::Integrate) {
        const auto paths = wsmac::integrate_paths(root, std::filesystem::path(exe_dir()) / wsm::product::kUserCliExe, std::cerr);
        if (!paths) return 1;
        const bool ok = parsed.opt.remove ? wsmac::integrate_remove(*paths, std::cerr) : wsmac::integrate(*paths, std::cerr);
        if (ok && parsed.opt.remove) std::cout << "Removed the Windows Terminal profile and WSMac's ssh entries.\n";
        if (ok && !parsed.opt.remove) {
            std::cout << "Added the Windows Terminal profile and the ssh entry \"wsmac\" (" << paths->instance << ")";
            for (const auto& h : paths->hosts)
                if (!h.key.empty()) std::cout << ", \"wsmac-" << h.instance << "\"";
            std::cout << ".\n";
        }
        return ok ? 0 : 1;
    }
    return wsmac::run_control(parsed.opt, token, wsm::core::api_port(), std::cout, std::cerr, current_shares(root));
}
