// quince: the WSL-style command line for the macOS guest (P2).
#include "wsmac/cli.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/keychain.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/wsmac_config.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

using wsmac::Verb;

// A cold macOS boot to sshd took minutes on the test host (L-219); allow slow disks.
constexpr uint32_t kGuestBootMs = 10 * 60 * 1000;

// The shares macOS sees, read from the data root (owner's policy); none while sharing is off.
// With [automount] enabled = false, C2 makes no /Volumes links, so nothing is mapped either.
std::vector<wsm::runtime::Share> current_shares(const std::string& root) {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(root) / "runtime" / "config" / "share-off", ec)) return {};
    if (!wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).automount_enabled) return {};
    return wsm::runtime::effective_shares(wsm::runtime::load_shares(root));
}

// Run and Shell: wake the runtime, then run the command over the system ssh. 255 = guest not reachable.
int run_guest(const wsmac::Options& o, const std::string& root, const std::string& token, uint16_t port) {
    const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000, port);
    if (!start || !start->is_object() || !start->value("ok", false)) {
        std::cerr << "quince: the macOS runtime didn't start: "
                  << (start && start->is_object() && start->contains("error") && (*start)["error"].is_string()
                          ? (*start)["error"].get<std::string>()
                          : std::string("Quince's service did not answer"))
                  << "\n";
        return 255;
    }
    uint16_t ssh_port = 0;
    if (!wsmac::wait_for_guest(token, port, kGuestBootMs, &ssh_port)) {
        std::cerr << "quince: the macOS guest did not answer within " << kGuestBootMs / 60000 << " minutes.\n";
        return 255;
    }
    auto g = wsm::runtime::guest_ssh_for_root(root);   // the instance quinced runs (wait_for_guest)
    if (ssh_port) g.port = ssh_port;
    if (g.ssh_exe.empty()) { std::cerr << "quince: " << wsm::runtime::ssh_tools_missing_message() << "\n"; return 255; }
    if (g.key.empty()) { std::cerr << "quince: the guest SSH key is missing. Finish Quince setup first.\n"; return 255; }

    wsmac::RemoteSpec spec;
    spec.run_id = wsmac::new_run_id();
    if (spec.run_id.empty()) { std::cerr << "quince: can't make a run id (getrandom failed).\n"; return 1; }
    std::error_code cwd_ec;
    const auto here = std::filesystem::current_path(cwd_ec);   // a deleted folder: ~ and the notice
    spec.guest_cwd = wsmac::resolve_guest_cwd(o, here.string(), current_shares(root), std::cerr);
    const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
    if (!o.user) for (const auto& w : cfg.warnings) std::cerr << "quince: config: " << w << "\n";
    spec.user = wsmac::effective_user(o, cfg);
    spec.exec = o.exec;
    // The host proxy (env, then GNOME) goes to the guest command; QUINCEENV may override it. Never logged: URLs can hold credentials.
    spec.env = wsm::runtime::proxy_env(wsm::runtime::effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, [] { return wsm::runtime::read_host_proxy(); }));
    // Only what QUINCEENV names leaves the host; the host environment is never sent wholesale.
    const char* qenv = std::getenv("QUINCEENV");
    auto qvars = wsmac::quinceenv_vars(
        qenv ? qenv : "",
        [](const std::string& n) -> std::optional<std::string> {
            const char* v = std::getenv(n.c_str());
            return v ? std::optional<std::string>(v) : std::nullopt;
        },
        current_shares(root), std::cerr);
    spec.env.insert(spec.env.end(), qvars.begin(), qvars.end());
    spec.words = o.args;
    std::string remote;
    try {
        remote = wsmac::build_remote_command(spec);
    } catch (const std::invalid_argument& e) {
        std::cerr << "quince: " << e.what() << "\n";
        return 2;
    }
    const auto mode = wsmac::choose_mode(isatty(0) == 1, isatty(1) == 1);
    const wsmac::Heartbeat keep_awake(token, port);
    return wsmac::run_session(g, mode, remote, spec.run_id, {},
                              [&token, port] { return wsmac::guest_still_running(token, port); });
}

// --install: Ctrl+C cancels setup (run_install posts /api/setup/cancel and exits 130).
std::atomic<bool> g_install_cancelled{false};
void install_sigint(int) { g_install_cancelled = true; }

} // namespace

int main(int argc, char** argv) {
    const auto parsed = wsmac::parse_args(std::vector<std::string>(argv + 1, argv + argc));
    if (!parsed.error.empty()) {
        std::cerr << "quince: " << parsed.error << "\nRun 'quince --help' for usage.\n";
        return 2;
    }
    const Verb verb = parsed.opt.verb;
    const uint16_t port = wsm::core::api_port();
    const bool install = verb == Verb::Install;
    const bool guest = verb == Verb::Run || verb == Verb::Shell;
    const bool proxy = verb == Verb::SshProxy;   // ssh's ProxyCommand: exit 255 like ssh on failure, never a byte on stdout
    // Exit 3 before anything starts: the licence must be accepted on the command line.
    if (install && !parsed.opt.accept_license) return wsmac::run_install(parsed.opt, {}, port, std::cout, std::cerr);
    const std::string root = wsm::core::resolve_wsm_root();
    if (verb == Verb::Integrate) {   // host files only: no service needed
        const auto env = [](const char* n) { const char* v = std::getenv(n); return std::string(v ? v : ""); };
        // The path pinned in the ssh config and launcher is the stable one (in an AppImage the mount
        // changes every run): a versioned install or a replaced binary needs --integrate again (P3).
        const auto exe = wsm::core::stable_tool_path(wsm::product::kUserCliExe);
        if (exe.empty() && !parsed.opt.remove) {   // --remove writes no path
            const char* image = std::getenv("APPIMAGE");
            if (image && *image) std::cerr << "quince: run `" << image << " install` first\n";
            else std::cerr << "quince: cannot find this program's own path (/proc/self/exe); nothing was changed\n";
            return 1;
        }
        const auto paths = wsmac::integrate_paths(env("HOME"), env("XDG_CONFIG_HOME"), env("XDG_DATA_HOME"), root, exe, std::cerr);
        if (!paths) return 1;
        const bool ok = parsed.opt.remove ? wsmac::integrate_remove(*paths, std::cerr) : wsmac::integrate(*paths, std::cerr);
        if (ok) std::cout << (parsed.opt.remove ? "Removed" : "Added") << " the ssh entry \"" << wsm::product::kGuestHostKeyAlias << "\" and the Quince shell launcher.\n";
        return ok ? 0 : 1;
    }
    // Auto-update: the rollback is the installed AppImage's own verb; it needs no service.
    if (verb == Verb::Update && parsed.opt.args == std::vector<std::string>{"--rollback"}) return wsmac::update_rollback(std::getenv("APPIMAGE"), std::cerr);
    if (verb == Verb::Quit) {
        // P5 Q1: never starts the service it is asked to stop; only this install's quinced counts
        // (by file identity, never by name; in an AppImage by the unit's MainPID).
        const auto daemon = wsm::core::sibling_daemon_exe();
        const auto daemon_running = [&daemon] {
            return wsm::api::daemon_running(wsm::api::unit_main_pid, [&daemon] { return !daemon.empty() && !wsm::runtime::processes_running_executable(daemon).empty(); });
        };
        if (!daemon_running()) { std::cout << "Quince is not running.\n"; return 0; }
        const auto t = wsm::core::read_api_token(root);
        if (!t) { std::cerr << "quince: can't read Quince's API token.\n"; return 1; }
        return wsmac::run_quit(*t, port, std::cout, std::cerr, daemon_running);
    }
    std::string token;
    if (verb != Verb::Help && verb != Verb::Version && verb != Verb::PathTool) {
        if (const std::string why = wsm::api::ensure_service(wsm::core::exe_dir(), port); !why.empty()) {
            std::cerr << "quince: " << why << "\n";
            return install || guest || proxy ? 255 : 1;
        }
        // quinced writes the token on its first start: wait for it, at most 5 s.
        for (int i = 0; i < 50 && token.empty(); ++i) {
            if (auto t = wsm::core::read_api_token(root)) token = *t;
            else std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (token.empty()) {
            std::cerr << "quince: can't read Quince's API token.\n";
            return install || guest || proxy ? 255 : 1;
        }
    } else if (verb == Verb::Version) {
        // Best effort; api::request sends it only to this install's quinced (P1's per-connection check).
        if (auto t = wsm::core::read_api_token(root)) token = *t;
    }
    if (guest) return run_guest(parsed.opt, root, token, port);
    if (proxy) {
        // The port is read per connection (it can move); ssh_proxy_port starts macOS and waits for its sshd.
        const auto ssh_port = wsmac::ssh_proxy_port(parsed.opt.instance, token, port, kGuestBootMs, std::cerr);
        if (!ssh_port) return 255;
        const wsmac::Heartbeat keep_awake(token, port);   // B3: the guest stays awake while the connection lasts
        return wsmac::relay_ssh(STDIN_FILENO, STDOUT_FILENO, *ssh_port);
    }
    if (install) {
        struct sigaction sa {};
        sa.sa_handler = install_sigint;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, nullptr);
        return wsmac::run_install(parsed.opt, token, port, std::cout, std::cerr, &g_install_cancelled);
    }
    if (verb == Verb::FileAccess) {
        // The probe and the System Settings pane need macOS running and its desktop up.
        const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000, port);
        if (!start || !start->is_object() || !start->value("ok", false) || !wsmac::wait_for_guest(token, port, kGuestBootMs)) {
            std::cerr << "quince: the macOS runtime didn't start.\n";
            return 1;
        }
        const wsmac::Heartbeat keep_awake(token, port);
        return wsmac::run_file_access(parsed.opt, token, port, std::cout, std::cerr);
    }
    if (verb == Verb::KeychainImport || verb == Verb::KeychainUnlock) {
        // P4 K1: an identity's password from the terminal without echo, or the first line of a
        // redirected stdin; never from the command line (D-9). It goes to quinced in the body only.
        wsmac::Options o = parsed.opt;
        if (verb == Verb::KeychainImport) {
            const auto kind = wsm::runtime::keychain_item_kind(std::filesystem::path(o.args.at(0)));
            if (!kind) { std::cerr << "quince: give a .p12, .pfx, .mobileprovision or .provisionprofile file.\n"; return 2; }
            if (*kind == wsm::runtime::KeychainItem::Identity) {
                const auto pw = wsmac::read_secret_line(STDIN_FILENO, "Password for " + o.args[0] + ": ");
                if (!pw) { std::cerr << "quince: password too long (4096 bytes or more).\n"; return 2; }
                o.password = *pw;
            }
        }
        const auto start = wsm::api::run_job("/api/vm/start", nlohmann::json::object(), token, 905000, port);
        if (!start || !start->is_object() || !start->value("ok", false) || !wsmac::wait_for_guest(token, port, kGuestBootMs)) {
            std::cerr << "quince: the macOS runtime didn't start.\n";
            return 255;
        }
        const wsmac::Heartbeat keep_awake(token, port);
        return wsmac::run_control(o, token, port, std::cout, std::cerr);
    }
    return wsmac::run_control(parsed.opt, token, port, std::cout, std::cerr, current_shares(root));
}
