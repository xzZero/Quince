// quince: the WSL-style command line for the macOS guest (P2).
#include "wsmac/cli.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/wsmac_config.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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

// Ruling R2: these verbs' main() branches come back with the P2 task that ports their code.
const char* unsupported_until(Verb v) {
    switch (v) {
    case Verb::Run:
    case Verb::Shell: return "B2";            // the guest session (C3's cwd and D3's QUINCEENV join it)
    case Verb::SshProxy:
    case Verb::Integrate: return "F2";
    case Verb::KeychainImport:
    case Verb::KeychainUnlock: return "X1";
    case Verb::Devtools: return "X2";
    default: return nullptr;
    }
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
    if (const char* task = unsupported_until(verb)) {
        std::cerr << "quince: this command is unsupported until P2 task " << task << ".\n";
        return 1;
    }
    const uint16_t port = wsm::core::api_port();
    const bool install = verb == Verb::Install;
    // Exit 3 before anything starts: the licence must be accepted on the command line.
    if (install && !parsed.opt.accept_license) return wsmac::run_install(parsed.opt, {}, port, std::cout, std::cerr);
    const std::string root = wsm::core::resolve_wsm_root();
    if (verb == Verb::Quit) {
        // P5 Q1: never starts the service it is asked to stop; only this install's quinced counts
        // (by file identity, never by name).
        const auto daemon = wsm::core::sibling_daemon_exe();
        const auto daemon_running = [&daemon] {
            return !daemon.empty() && !wsm::runtime::processes_running_executable(daemon).empty();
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
            return install ? 255 : 1;
        }
        // quinced writes the token on its first start: wait for it, at most 5 s.
        for (int i = 0; i < 50 && token.empty(); ++i) {
            if (auto t = wsm::core::read_api_token(root)) token = *t;
            else std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (token.empty()) {
            std::cerr << "quince: can't read Quince's API token.\n";
            return install ? 255 : 1;
        }
    } else if (verb == Verb::Version) {
        // Best effort; api::request sends it only to this install's quinced (P1's per-connection check).
        if (auto t = wsm::core::read_api_token(root)) token = *t;
    }
    if (install) {
        struct sigaction sa {};
        sa.sa_handler = install_sigint;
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
    return wsmac::run_control(parsed.opt, token, port, std::cout, std::cerr, current_shares(root));
}
