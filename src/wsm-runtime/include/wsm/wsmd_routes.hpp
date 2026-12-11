#pragma once
// quinced's API routes on the ApiRouter. WsmdContext holds what the handlers used as locals of
// wsmd's main; it must outlive the router. P1 builds the core group (wsmd_routes.cpp); the
// interop (P2), desktop (P3) and instances (P4) groups live in wsmd_routes_{interop,desktop,instances}.cpp
// and bring back their own context members (each file's header names them).
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/interop.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/keyboard_map.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/webdav_server.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace wsm::runtime {

// Every std::function member may be empty: the route then uses the default named beside it.
struct WsmdContext {
    const std::string& root;
    const std::string& ui_dir;                 // asset_dir() / "manager" (K1)
    Provisioner& provisioner;
    RuntimeHost& runtime;
    WebDavServer& share;
    GuestLink& guest_link;                     // P2 E2 subscribes through it
    const std::string& share_off_file;
    std::atomic<int64_t>& cli_keepalive_ms;    // steady-clock ms of the last POST /api/vm/keepalive; 0 = none
    JobRunner& jobs;                           // long operations (TD-04)
    AppRegistry& apps;                         // A6
    std::mutex& apps_mu;                       // lock order: the router's exclusive slot, then apps_mu
    AppInstaller& installer;                   // A6
    std::function<void(const AppBundleInfo&)> on_app_removed;   // default no-op; P3 removes launchers
    std::function<bool(bool)> configure_startup;            // default: systemctl --user enable/disable
    std::function<bool()> auto_start_enabled;               // default: systemctl --user is-enabled
    std::function<std::vector<uint16_t>()> forwarded_ports; // default: {} until P2 E2
    std::function<bool()> extra_busy;                       // default: false; P2 E2: forwarder.active()
    std::function<std::string()> pick_folder;               // default: "" (cancelled); P3 adds a portal picker
    std::function<int(const std::string&, std::string*)> guest_command;
        // default: guest_exec when guest_link.connected() (then note_activity), else -1
    std::function<bool(const std::filesystem::path&)> open_file;
        // default: spawn_detached({"/usr/bin/xdg-open", path}); false without WAYLAND_DISPLAY/DISPLAY
    std::function<void()> remount_share;                    // replaces streamer.set_share
    std::function<void(const KeyboardMap&)> apply_keyboard; // beta.1 import; default empty (nothing applied until P3's key path)
    std::function<void()> request_quit;                     // beta.1 import; quinced: raise its own SIGTERM (A5b's one exit path)
    std::function<int(const std::vector<std::string>& args, std::string* out)> gsettings;
    std::string gsettings_bin;   // default /usr/bin/gsettings; tests point it at a fake script
        // P3 M3: runs gsettings <args> (the theme accent, Pin to dash); default /usr/bin/gsettings, no shell, 3 s; the exit code, -1 when it did not run
    // P2 D1 (I7, R1): the interop group (wsmd_routes_interop.cpp).
    std::string interop_token;   // the guest's own token (load_or_create_interop_token); empty: no guest routes
    std::function<std::string(const InteropPlan&)> interop_launch;
        // default: launch_interop(plan, shares); "" when started, else the reply's error
    std::function<int(const std::string& stdin_text, uint32_t timeout_ms, const std::function<void(const std::string&)>& on_line)> guest_script;
        // beta.1 (devtools, keychain); default: run_guest_script when guest_link.connected(), else -1
    std::atomic<int> guest_busy{0};  // route-driven guest commands running (P2-JOBS); read by quinced's idle supervisor
    std::function<int(const char* verb, const std::string& input, std::string& output)> git_credential;
        // beta.1; default: run_git_credential(host_git_exe(shares), ...), -2 when there is no trusted git
};

void register_wsmd_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);
// GET /api/settings/auto-start's answer: ctx.auto_start_enabled, else systemctl --user is-enabled quinced.service.
bool auto_start_enabled(WsmdContext& ctx);
// P2 D1: /api/interop/exec and /api/interop/git-credential (guest-reachable, interop token only),
// /api/devtools/install, /api/keychain/import and /unlock (wsmd_routes_interop.cpp).
void register_interop_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);

} // namespace wsm::runtime
