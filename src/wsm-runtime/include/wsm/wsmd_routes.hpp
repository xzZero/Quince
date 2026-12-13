#pragma once
// quinced's API routes on the ApiRouter. WsmdContext holds what the handlers used as locals of
// wsmd's main; it must outlive the router. P1 builds the core group (wsmd_routes.cpp); the
// interop (P2), desktop (P3) and instances (P4) groups live in wsmd_routes_{interop,desktop,instances}.cpp
// and bring back their own context members (each file's header names them).
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/instance_snapshot.hpp"
#include "wsm/interop.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/keyboard_map.hpp"
#include "wsm/port_rules.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/webdav_server.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace wsm::desktop { class WindowSink; }

namespace wsm::runtime {

class WindowStreamer;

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
    std::function<std::string()> pick_folder;               // default: "" (cancelled); quinced (P3 W7): portal_pick
    std::function<std::string()> pick_storage;              // /api/setup/storage's own picker (title); default: pick_folder
    std::function<uint64_t(const std::filesystem::path&)> free_bytes;   // /api/setup/storage's 59.7 GB check; default: std::filesystem::space
    std::function<int(const std::string&, std::string*)> guest_command;
        // default: guest_exec when guest_link.connected() (then note_activity), else -1
    std::function<bool(const std::filesystem::path&)> open_file;
        // default: spawn_detached({"/usr/bin/xdg-open", path}); false without WAYLAND_DISPLAY/DISPLAY
    std::function<void()> remount_share;                    // replaces streamer.set_share
    std::function<void(const KeyboardMap&)> apply_keyboard; // beta.1 import; default empty (nothing applied until P3's key path)
    std::function<void(bool)> apply_scroll;                 // WSMac B-6: a saved [input] scrollDirection (true = natural) at once; default empty
    std::function<void()> request_quit;                     // beta.1 import; quinced: raise its own SIGTERM (A5b's one exit path)
    std::function<int(const std::vector<std::string>& args, std::string* out)> gsettings;
    std::string gsettings_bin;   // default /usr/bin/gsettings; tests point it at a fake script
        // P3 M3: runs gsettings <args> (the theme accent, Pin to dash); default /usr/bin/gsettings, no shell, 3 s; the exit code, -1 when it did not run
    std::chrono::milliseconds host_proxy_ttl{5000};   // GNOME's proxy (up to 4 gsettings reads) is reused this long; tests: 0
    // P2 D1 (I7, R1): the interop group (wsmd_routes_interop.cpp).
    std::string interop_token;   // the guest's own token (load_or_create_interop_token); empty: no guest routes
    std::function<std::string(const InteropPlan&)> interop_launch;
        // default: launch_interop(plan, shares); "" when started, else the reply's error
    std::function<int(const std::string& stdin_text, uint32_t timeout_ms, const std::function<void(const std::string&)>& on_line)> guest_script;
        // beta.1 (devtools, keychain); default: run_guest_script when guest_link.connected(), else -1
    std::atomic<int> guest_busy{0};  // route-driven guest commands running (P2-JOBS); read by quinced's idle supervisor
    std::function<int(const char* verb, const std::string& input, std::string& output)> git_credential;
        // beta.1; default: run_git_credential(host_git_exe(shares), ...), -2 when there is no trusted git
    std::function<void(bool)> clipboard_changed;   // P3 W5: POST /api/settings/clipboard applied; default empty
    // P3 N1: the port-rules routes. hmp: one HMP line on the running QEMU (default: over its QMP socket,
    // runtime_hmp); port_probe: whether a rule's host port is free (default: port_rule_free). Tests inject both.
    Hmp hmp;
    PortProbe port_probe;
    // P3 W7 (J5): the desktop group (wsmd_routes_desktop.cpp, built in quince-wayland). quinced
    // creates the streamer at start and starts it on the first host connection.
    WindowStreamer* streamer = nullptr;            // null: the desktop routes answer 503
    // The host desktop, connected on first use (spec 9: resolve_wayland_display, then
    // WaylandHost::connect, kept until display_lost). nullptr: no graphical session (default).
    std::function<desktop::WindowSink*()> desktop;
    std::function<bool()> display_connected;       // GET /api/vm/status "display"; never connects. Default: false
    std::function<size_t()> open_windows;          // GET /api/vm/status "open_windows". Default: 0
    std::function<void()> apply_ui_scale;          // after POST /api/settings/ui-scale saved it; default empty
    // After POST /api/settings/file-associations, with the new state; false: not applied, and the
    // marker stays as it was. Empty (default): only the marker changes.
    std::function<bool(bool)> file_associations;
    std::function<std::string()> pick_app;         // POST /api/dialog/pick-app; default: "" (cancelled); quinced: portal_pick
    std::string usb_sysfs = "/sys";                // P3 D2: where /api/usb/* read bus/usb/devices and class/net; tests use a fake tree
    // P4 R1: qemu-img for the instances group (export, import, snapshot, clone). Empty (default):
    // the bundled qemu-img (wsm::core::tool_path) through run_reims; tests stand in for it.
    RunTool qemu_img;
    // Auto-update (0.3.0): /api/update/* and check_for_update. Tests replace fetch and run_updater.
    std::function<int(const std::string& url, std::string* body)> fetch;
        // GET url into body; the exit code (0 = ok). Default: curl, else wget, 20 s, User-Agent Quince/<version>
    std::function<int(const std::vector<std::string>& args)> run_updater;
        // the installed AppImage's `update <args>` (AppRun); the exit code. Default: spawns appimage
    std::filesystem::path appimage;   // the installed AppImage; empty (default): $APPIMAGE from quinced's environment
    // Held by apply_staged_update across "hold starts, check nothing runs, register the serial apply job", and by
    // every job route and setup begin/repair across "check the hold, start": nothing begins between the check and the apply.
    std::mutex update_gate;
};

// The Display setting (runtime/config/ui-scale): "auto" or a percentage 100..300 in steps of 25.
std::string ui_scale_setting(const std::string& root);
// Logical px per guest point for a setting: auto = 1 (GNOME scales our logical px itself).
float ui_scale_factor(const std::string& setting);
// The XDG desktop portal FileChooser (gdbus, no shell): the chosen path, "" when cancelled or failed.
// options: the OpenFile a{sv} in GVariant text, e.g. "{'directory': <true>}" or kInstallerFilter.
std::string portal_pick(const std::string& title, const std::string& options);
// The FileChooser filter for an app to add: the files POST /api/apps/install takes (install_kind_of,
// beta.1's dialog list plus the tar kinds), then every file.
inline constexpr const char* kInstallerFilter =
    "{'filters': <[('macOS apps and installers', [(uint32 0, '*.dmg'), (uint32 0, '*.pkg'), (uint32 0, '*.mpkg'), "
    "(uint32 0, '*.zip'), (uint32 0, '*.xip'), (uint32 0, '*.app'), (uint32 0, '*.tar'), (uint32 0, '*.tar.gz'), (uint32 0, '*.tgz'), "
    "(uint32 0, '*.tar.bz2'), (uint32 0, '*.tar.xz')]), ('All files', [(uint32 0, '*')])]>}";
inline constexpr const char* kDirectoryOption = "{'directory': <true>}";
// A `gdbus monitor` line: nullopt when it is not the Response for request handle; else the path,
// or "" for a cancel, a failure or a URI that is not file:///... (strict percent decoding).
std::optional<std::string> portal_response_path(const std::string& line, const std::string& handle);

void register_wsmd_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);
// Auto-update: asks GitHub for a newer release when [update] check is daily and the last check is 24 h old
// (force: whatever its age), keeps the answer in <root>/update.json (an error keeps the last good result) and
// returns GET /api/update/status's answer. [update] check = off stops the automatic checks only: force (the user
// asked: POST /api/update/check, quince --update) always asks.
nlohmann::json check_for_update(WsmdContext& ctx, bool force);
// A staged update (.update/ready -> <v>): holds macOS starts (and, through update_gate, every job route and setup),
// then, if no macOS runs and no other job, app install or setup is busy, runs the AppRun verb `update --apply` as a
// serial job (verifies again, swaps, restarts quinced). Starts are free again unless it was Applied.
enum class ApplyResult { None, Held, Applied, Failed };   // nothing staged; kept staged; swapped in; --apply failed
ApplyResult apply_staged_update(WsmdContext& ctx);
// GET /api/settings/auto-start's answer: ctx.auto_start_enabled, else systemctl --user is-enabled quinced.service.
bool auto_start_enabled(WsmdContext& ctx);
// P2 D1: /api/interop/exec and /api/interop/git-credential (guest-reachable, interop token only),
// /api/devtools/install, /api/keychain/import and /unlock (wsmd_routes_interop.cpp).
void register_interop_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);
// P3 W7: app windows, the stream and the UI settings (wsmd_routes_desktop.cpp, in quince-wayland).
void register_desktop_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);
// P4 R1: /api/instances* (wsmd_routes_instances.cpp); register_wsmd_routes calls it.
void register_instance_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);

} // namespace wsm::runtime
