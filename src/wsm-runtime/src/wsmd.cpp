// quinced: the headless Quince daemon (systemd user unit). One per data root; the API on
// 127.0.0.1, the WebDAV share for the guest, the guest link and the idle supervisor. SIGTERM,
// SIGINT or SIGHUP (or POST /api/quit) is the one exit path, and it shuts macOS down first.
#include "wsm/api_client.hpp"
#include "wsm/api_router.hpp"
#include "wsm/api_token.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/clipboard_bridge.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/guest_clock.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/icon_png.hpp"
#include "wsm/doc_types.hpp"
#include "wsm/http_server.hpp"
#include "wsm/interop_token.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/log_file.hpp"
#include "wsm/paths.hpp"
#include "wsm/port_forwarder.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/reims_contract.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/shell_integration.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/single_instance.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/wayland_display.hpp"
#include "wsm/wayland_host.hpp"
#include "wsm/webdav_server.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/wsmd_routes.hpp"

#include <poll.h>
#include "manager_logic.hpp"

#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;

int64_t clock_ms(clockid_t id) {
    timespec ts{};
    clock_gettime(id, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// The text of `systemctl --user show-environment` (W0: where a unit finds WAYLAND_DISPLAY), at most
// 256 KiB within 3 s; "" when it fails.
std::string manager_environment() {
    int fd = -1;
    const pid_t pid = wsm::runtime::spawn_owned({"/usr/bin/systemctl", "--user", "show-environment"}, {.stdout_read = &fd});
    if (pid < 0) return {};
    std::string out;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
        pollfd p{fd, POLLIN, 0};
        if (left <= 0 || ::poll(&p, 1, static_cast<int>(left)) <= 0) break;
        char buf[4096];
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0 || out.size() > (256u << 10)) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    if (wsm::runtime::wait_owned(pid, std::chrono::milliseconds(200)) != 0) {
        wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200));
        return {};
    }
    return out;
}

int fail(const std::string& msg) {
    std::cerr << "[quinced] " << msg << "\n";
    return 1;
}

} // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);
    wsm::core::block_stop_signals();   // every thread inherits the mask; only the loop below takes them

    const std::string wsm_root = wsm::core::resolve_wsm_root();
    if (wsm_root.empty()) return fail("No data folder: set QUINCE_ROOT, XDG_DATA_HOME or HOME.");
    const fs::path assets = wsm::core::asset_dir();
    if (assets.empty()) return fail("The asset folder (share/quince beside bin/) is missing.");

    // A second quinced steps back before any side effect: no file or port writes (TD-11).
    const fs::path run_dir = wsm::core::runtime_dir();
    if (run_dir.empty())
        return fail("XDG_RUNTIME_DIR is not set or not private; start quinced from a logged-in session or as a user service.");
    const wsm::core::SingleInstance one_daemon(run_dir / wsm::core::daemon_lock_name());
    if (!one_daemon.acquired()) {
        std::cerr << "[quinced] Quince is already running\n";
        return 0;
    }

    if (!wsm::core::ensure_private_dir(wsm_root)) return fail("The data folder " + wsm_root + " is not a private folder of this user.");

    // The API: only clients holding the per-install token, on 127.0.0.1 with the expected Host and
    // Origin (TD-01, TD-40). Bound before any thread starts, so a failed bind leaves nothing running.
    const auto api_token = wsm::core::load_or_create_api_token(wsm_root);
    if (!api_token) return fail("Cannot create or read the API token in " + wsm::core::api_token_path(wsm_root).string());
    const uint16_t port = wsm::core::api_port();
    wsm::http::ApiRouter router(*api_token, port);
    wsm::http::HttpServer server(router);
    if (std::string err; !server.listen(port, err)) return fail(err);

    const fs::path root_path(wsm_root);
    const fs::path config_dir = root_path / "runtime" / "config";
    // Setup's payload holds the runtime password in plain text (Recovery needs it). Outside a
    // running setup nobody needs it: remove what an interrupted setup left behind (TD-10).
    if (std::error_code ec; !fs::exists(wsm::runtime::VmPaths{root_path, wsm::runtime::default_instance(root_path)}.setup_running(), ec)) fs::remove_all(root_path / "cache/tmp/wsm-payload", ec);
    {   // No instance job survives a restart: remove maintenance markers a crash left (security review L3).
        std::error_code mark_ec, rm_ec;
        fs::remove(config_dir / "maintenance-running", mark_ec);
        for (fs::directory_iterator it(config_dir / "instances", mark_ec), end; !mark_ec && it != end; it.increment(mark_ec))
            fs::remove(it->path() / "maintenance-running", rm_ec);
    }
    // New installations get their own reims-ctl registry; existing ones keep the shared one.
    if (!std::getenv("REIMS_CTL_CONFIG_DIR") && wsm::runtime::should_isolate_reims_registry(root_path)) {
        const fs::path registry_dir = config_dir / "reims-ctl";
        if (!wsm::core::ensure_private_dir(registry_dir) || setenv("REIMS_CTL_CONFIG_DIR", registry_dir.c_str(), 1) != 0)
            return fail("Failed to configure the isolated runtime registry");
    }
    const std::string ui_dir = (assets / "manager").string();
    const fs::path runtime_log = root_path / "logs" / "runtime.log";

    wsm::runtime::set_active_instance(wsm::runtime::default_instance(root_path));
    wsm::runtime::Provisioner provisioner(wsm_root);
    wsm::runtime::RuntimeHost runtime(wsm_root, wsm::runtime::default_instance(root_path));
    // TD-07: one --version check at startup. Missing blocks setup (503); a mismatch is only logged.
    if (runtime.check_reims_ctl() == wsm::runtime::ReimsVersion::Mismatch)
        wsm::runtime::append_log(runtime_log, std::string("warning: reims-ctl is not the version Quince expects (") +
                                 wsm::runtime::kReimsCtlVersion + "); see docs/reims-ctl-contract.md\n");

    // The host folders in macOS (~/Linux/<share>). A random token, made once per data root, is
    // the only way in; off when runtime/config/share-off exists.
    const fs::path share_token_file = config_dir / "share-token";
    std::string share_token;
    if (auto t = wsm::core::read_secret_file(share_token_file, wsm::core::SecretPolicy::Regenerate); t && t->size() == 32) {
        share_token = *t;
    } else if (!wsm::core::random_hex(16, share_token) || !wsm::core::write_secret_file(share_token_file, share_token)) {
        return fail("Cannot create the share token in " + share_token_file.string());
    }
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), share_token);
    const std::string share_off_file = (config_dir / "share-off").string();
    {   // The default folder is made when it is shared (TD-06).
        const auto folder = wsm::runtime::default_share_folder(root_path);
        for (const auto& e : wsm::runtime::load_shares(root_path)) {
            std::error_code fec;
            if (e.path == folder && e.access != wsm::runtime::DriveAccess::Off) fs::create_directories(folder, fec);
        }
    }
    share.set_policy([root_path] { return wsm::runtime::effective_shares(wsm::runtime::load_shares(root_path)); });
    // H5: tokens, the runtime, Quince's own binaries and autostart folders, never shared.
    share.set_protected_paths(wsm::runtime::share_protected_paths(root_path, wsm::core::exe_dir(), assets));
    share.set_enabled(!fs::exists(share_off_file));
    share.set_allow_hard_links(wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).automount_allow_hard_links);   // L-106
    if (std::string serr; !share.start(serr)) std::cerr << "[quinced] Host folders not shared: " << serr << "\n";

    const auto guest_ssh = [&wsm_root]() -> std::optional<wsm::runtime::GuestSsh> { return wsm::runtime::guest_ssh_for_root(wsm_root); };
    wsm::runtime::GuestLink guest_link(guest_ssh, wsm::runtime::guest_probe);
    wsm::runtime::AppRegistry apps(wsm::runtime::instance_apps_file(wsm::runtime::active_vm(root_path)));   // L-319
    apps.load();
    std::mutex apps_mu;  // the registry is shared by HTTP requests and the installer thread
    wsm::runtime::AppInstaller installer(wsm_root, runtime, guest_link, guest_ssh, apps, apps_mu);
    wsm::runtime::ShareMounter mounter(
        [&](bool up) {
            return !up || wsm::runtime::mount_guest_share(wsm_root, wsm::runtime::guest_ssh_for_root(wsm_root), share.guest_url(),
                                                          !fs::exists(share_off_file));
        },
        [&] { return provisioner.busy(); });
    guest_link.subscribe([&](bool up) { mounter.request(up); });
    // P3 D1: macOS answering over ssh from a moved storage proves the move (its old copy may now
    // be deleted). Here too, not only in the streamer: a headless or CLI-only quinced never starts it.
    guest_link.subscribe([&](bool up) { if (up) wsm::runtime::mark_move_proven(wsm_root); });
    guest_link.start();

    std::atomic<int64_t> cli_keepalive_ms{0};
    std::atomic<int> app_sync_busy{0};
    wsm::runtime::JobRunner jobs;
    wsm::runtime::WsmdContext ctx{wsm_root, ui_dir, provisioner, runtime, share, guest_link, share_off_file,
                                  cli_keepalive_ms, jobs, apps, apps_mu, installer};
    // P3 W7: the Mac windows (spec 9). The streamer is made here and started only when a host display
    // connects, on first need only: an app launch (Manager, quince-launch), a Finder open, or the
    // Manager asking for the window list. Never because macOS came up (W7 review I1, L-325): a host
    // used only from the CLI keeps P2's idle rules (L-205, P2-JOBS) even under GNOME; CLI-only and
    // no-display hosts never touch Wayland, and a launch there answers 503.
    const fs::path xdg_runtime = [] { const char* x = std::getenv("XDG_RUNTIME_DIR"); return fs::path(x ? x : ""); }();
    wsm::runtime::WindowStreamer* streamer_p = nullptr;   // set below; LazyDesktop calls back only after connect()
    std::atomic<bool> quitting{false};   // set before streamer.stop(): a late connect() starts nothing (W7 review M3)
    wsm::desktop::HostEvents owner_events;
    owner_events.display_lost = [] { std::cerr << "[quinced] the Wayland display went away; Mac windows return on the next launch\n"; };
    wsm::desktop::LazyDesktop desktop(
        [&](wsm::desktop::HostEvents ev) -> std::unique_ptr<wsm::desktop::WindowSink> {
            const std::string name = wsm::desktop::resolve_wayland_display(std::getenv("WAYLAND_DISPLAY"), manager_environment, xdg_runtime);
            if (name.empty()) return nullptr;
            // [experimental] (P6 N1b, N2a): off by default; read each time Quince connects to the desktop, before
            // the host binds its globals (textInput off: no text-input object at all).
            const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
            streamer_p->set_horizontal_scroll(cfg.experimental.horizontal_scroll);
            streamer_p->set_text_input(cfg.experimental.text_input);
            streamer_p->set_fractional_scale(cfg.experimental.fractional_scale);   // P6 G2 (off: wp_fractional_scale not bound)
            streamer_p->set_dirty_windows_only(cfg.experimental.dirty_windows_only);   // P5 F2 (off: every window in the damage box)
            streamer_p->bind_input(ev);   // W3: merged into LazyDesktop's events (its display_lost is kept)
            auto host = wsm::desktop::WaylandHost::connect(name, std::move(ev));
            if (!host) std::cerr << "[quinced] cannot connect to the Wayland display " << name << "\n";
            return host;
        },
        owner_events,
        [&] {   // a new host: the keyboard setting's shortcut inhibitor, then every open window on it
            if (quitting.load()) return;
            const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
            streamer_p->set_keyboard(cfg.keyboard);
            streamer_p->set_natural_scroll(cfg.scroll_natural);   // WSMac B-6 [input] scrollDirection
            streamer_p->start();
            streamer_p->rescale();
        });
    wsm::runtime::WindowStreamer streamer(desktop, wsm_root, guest_ssh, guest_link);
    streamer_p = &streamer;
    streamer.set_share_list([&share] { return share.shares(); });
    streamer.set_share(share.guest_url(), !fs::exists(share_off_file));
    // W5 M4: a saved "off" holds from the start, so the host never reads the selection then.
    streamer.set_clipboard_enabled(wsm::runtime::clipboard_flag_on(config_dir / "clipboard-off"));
    desktop.set_ui_scale(wsm::runtime::ui_scale_factor(wsm::runtime::ui_scale_setting(wsm_root)));
    ctx.streamer = &streamer;
    ctx.desktop = [&]() -> wsm::desktop::WindowSink* { return quitting.load() ? nullptr : desktop.connect(); };
    ctx.display_connected = [&] { return desktop.connected(); };
    ctx.open_windows = [&] { return streamer.window_count(); };
    ctx.clipboard_changed = [&](bool on) { streamer.set_clipboard_enabled(on); };
    ctx.apply_ui_scale = [&] {   // the host re-sends viewports, popup positions and input regions (W4 shortcut)
        desktop.set_ui_scale(wsm::runtime::ui_scale_factor(wsm::runtime::ui_scale_setting(wsm_root)));
        streamer.rescale();
    };
    ctx.apply_keyboard = [&](const wsm::runtime::KeyboardMap& k) { streamer.set_keyboard(k); };
    ctx.apply_scroll = [&](bool natural) { streamer.set_natural_scroll(natural); };
    ctx.pick_folder = [] { return wsm::runtime::portal_pick("Choose a folder to share", wsm::runtime::kDirectoryOption); };
    ctx.pick_app = [] { return wsm::runtime::portal_pick("Choose a macOS app or installer", wsm::runtime::kInstallerFilter); };
    ctx.pick_storage = [] { return wsm::runtime::portal_pick("Choose where Quince keeps macOS", wsm::runtime::kDirectoryOption); };
    ctx.remount_share = [&] {
        streamer.set_share(share.guest_url(), !fs::exists(share_off_file));
        mounter.request(guest_link.connected());
    };
    // P3 L1: the .desktop launchers follow the registry: at start, after an install, and when an app is removed.
    std::mutex icons_mu;   // guest icons fetched by LauncherSync::prefetch, written by the install hook
    std::map<std::string, std::map<int, std::string>> fetched_icons;
    wsm::runtime::LauncherSync launchers{wsm::runtime::launcher_paths(),
        [&] { std::lock_guard<std::mutex> lk(apps_mu); return apps.list(); },
        [&](const std::string& id) {   // under LauncherSync::mu: writes only; the guest was asked in prefetch
            std::map<int, std::string> pngs;
            { std::lock_guard<std::mutex> lk(icons_mu); pngs = std::move(fetched_icons[id]); fetched_icons.erase(id); }
            const auto icons_dir = launchers.paths.icons_dir;
            if (!pngs.empty()) { wsm::runtime::install_app_icons(icons_dir, id, pngs); return; }
            if (wsm::runtime::app_icons_installed(icons_dir, id)) return;
            wsm::runtime::install_fallback_icon(icons_dir, id, wsm::runtime::fallback_app_icon(wsm_root, id));
        },
        [&](const std::string& id) { wsm::runtime::remove_app_icons(launchers.paths.icons_dir, id); }, {},
        [&](const std::string& id) { wsm::api::request("POST", "/api/apps/launch", *api_token, nlohmann::json{{"id", id}}.dump(), 10000, port); }};
    launchers.prefetch = [&] {   // the guest is asked here, outside LauncherSync::mu
        if (!guest_link.connected()) return;
        for (const auto& a : [&] { std::lock_guard<std::mutex> lk(apps_mu); return apps.list(); }()) {
            const auto icons_dir = launchers.paths.icons_dir;
            if (!wsm::runtime::valid_desktop_bundle_id(a.id) || !a.bundle_path.ends_with(".app")) continue;
            if (wsm::runtime::app_icons_installed(icons_dir, a.id) && !wsm::runtime::app_icon_is_fallback(icons_dir, a.id)) continue;
            const auto g = guest_ssh();
            std::string out;
            if (!g || wsm::runtime::guest_exec(*g, wsm::runtime::guest_icon_command(a.bundle_path), 20000, &out) != 0) continue;
            auto pngs = wsm::runtime::parse_icon_lines(out);
            if (!pngs.empty()) { std::lock_guard<std::mutex> lk(icons_mu); fetched_icons[a.id] = std::move(pngs); }
        }
    };
    // P3 L3: document types from the guest's Info.plist, once per app, before its launcher is written.
    const auto fetch_doc_types = [&](const std::string& id) {
        wsm::runtime::AppBundleInfo a;
        { std::lock_guard<std::mutex> lk(apps_mu); if (!apps.find(id, a)) return; }
        if (!a.mime_types.empty() || !a.bundle_path.ends_with(".app") || !guest_link.connected()) return;
        const auto g = guest_ssh();
        std::string out;
        if (!g || wsm::runtime::guest_exec(*g, wsm::runtime::guest_doc_types_command(a.bundle_path), 20000, &out) != 0) return;
        std::ifstream gf("/usr/share/mime/globs2", std::ios::binary);
        std::string globs((std::istreambuf_iterator<char>(gf)), {});
        if (globs.size() > (8u << 20)) globs.clear();
        a.mime_types = wsm::runtime::mime_types_from_plist_text(out, globs);
        if (a.mime_types.empty()) return;
        std::lock_guard<std::mutex> lk(apps_mu);
        wsm::runtime::AppBundleInfo cur;
        if (!apps.find(id, cur)) return;
        cur.mime_types = a.mime_types;
        apps.upsert(cur);
        apps.save();
    };
    launchers.sync();
    installer.on_installed = [&](const std::vector<std::string>& ids, bool open_after) {
        for (const auto& id : ids) fetch_doc_types(id);
        launchers.on_installed(ids, open_after);
    };
    ctx.on_app_removed = [&](const wsm::runtime::AppBundleInfo& gone) { launchers.on_app_removed(gone); };
    ctx.file_associations = [](bool on) { return wsm::runtime::set_install_associations(on); };
    // P3 M1 (L-326): the quit marker before the signal, so the Manager that asked waits for this
    // process (and a Manager started meanwhile waits too) instead of talking to a daemon about to exit.
    const std::string quit_dir = wsm::runtime::runtime_socket_dir(wsm_root);
    ctx.request_quit = [quit_dir] { wsm::manager::write_quit_marker(quit_dir, getpid()); kill(getpid(), SIGTERM); };
    // P2 D1: the guest's own token (guest_link deploys the same file); empty: no guest routes.
    // P2 E2: localhost forwarding. Polls guest_link every 500 ms on its own thread (I15); an active
    // forward holds off the idle pause, and /api/forwards lists the ports.
    wsm::runtime::PortForwarder forwarder(
        guest_ssh, wsm::runtime::spawn_owned_ssh, [&] { return guest_link.connected(); },
        [&] {   // the forwarder reads this every loop, so a hand edit of allowHardLinks lands within a few seconds while it runs, otherwise at next start
            auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
            share.set_allow_hard_links(cfg.automount_allow_hard_links);
            return cfg;
        },
        [&](const std::string& s) { wsm::runtime::append_log(runtime_log, "forward: " + s + "\n"); });
    ctx.forwarded_ports = [&] { return forwarder.forwarded(); };
    ctx.extra_busy = [&] { return forwarder.active(); };
    ctx.interop_token = wsm::runtime::load_or_create_interop_token(wsm_root);
    if (ctx.interop_token.empty()) std::cerr << "[quinced] Interop is off: cannot create or read the interop token\n";
    wsm::runtime::register_wsmd_routes(router, ctx);
    wsm::runtime::register_interop_routes(router, ctx);
    wsm::runtime::register_desktop_routes(router, ctx);
    forwarder.start();
    server.start();
    std::cout << "[quinced] listening on http://127.0.0.1:" << port << std::endl;

    // Auto-update (0.3.0): the daily check (check_for_update sends nothing within 24 h of the last one, or with
    // [update] check = off), and an update staged while macOS ran, applied once macOS is off and nothing else
    // runs (the AppRun verb verifies it again and restarts quinced). Detached, like the supervisor below.
    std::thread([&] {
        pthread_setname_np(pthread_self(), "wsmac-update");
        std::this_thread::sleep_for(std::chrono::minutes(2));
        for (; !quitting.load(); std::this_thread::sleep_for(std::chrono::minutes(10))) {
            wsm::runtime::check_for_update(ctx, false);
            if (!jobs.any_running() && !installer.busy() && !provisioner.busy()) wsm::runtime::apply_staged_update(ctx);
        }
    }).detach();

    // Keeps the runtime warm, like a phone keeps apps in memory: boot it in the background once
    // (so the first app opens in seconds, not minutes), and pause it (vCPUs stopped, no CPU use)
    // after a few idle minutes. Detached and never joined: main ends with _exit, so the
    // references the threads hold stay valid.
    std::thread([&] {
        pthread_setname_np(pthread_self(), "wsmac-supervise");
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::string e;
        // Only a runtime that finished setup, and only when the user unit is enabled (Settings >
        // start with the session). The cheap checks come first: a data root with no runtime never
        // spawns systemctl.
        if (runtime.status().state != wsm::runtime::RtState::NotInstalled && fs::exists(runtime.current().ready_marker()) &&
            wsm::runtime::auto_start_enabled(ctx))
            runtime.ensure_running(e);
        int64_t idle_since = 0;
        int64_t idle_paused_at = 0;   // when the idle rule below paused the runtime
        int64_t trial_since = 0;
        // P4 E1: a paused or suspended VM keeps its old time; set the guest clock from the host's
        // after a resume, or when the host slept (CLOCK_MONOTONIC stops while it sleeps).
        auto prev_st = runtime.status().state;
        int64_t last_wall = clock_ms(CLOCK_REALTIME), last_mono = clock_ms(CLOCK_MONOTONIC);
        wsm::runtime::PortRuleSync port_rule_sync;   // N1 (B-5): manual port rules, once per QEMU process
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            // Applies the saved rules to each new QEMU as soon as its QMP answers (a failed pass is retried).
            const auto rs = wsm::runtime::port_rule_pass(port_rule_sync, runtime, wsm_root, wsm::runtime::port_rule_free,
                [&](const std::string& line) { wsm::runtime::append_log(runtime_log, "port rules: " + line + "\n"); });
            const auto st = rs.state;
            {
                const int64_t wall = clock_ms(CLOCK_REALTIME), mono = clock_ms(CLOCK_MONOTONIC);
                const bool slept = wsm::runtime::host_slept(wall - last_wall, mono - last_mono);
                last_wall = wall;
                last_mono = mono;
                const bool resumed = prev_st == wsm::runtime::RtState::Paused && st == wsm::runtime::RtState::Running;
                prev_st = st;
                if ((resumed || slept) && st == wsm::runtime::RtState::Running && guest_link.connected())
                    std::thread([&wsm_root, runtime_log] {
                        const auto g = wsm::runtime::guest_ssh_for_root(wsm_root);
                        std::string out;
                        if (wsm::runtime::guest_exec(g, "date -u +%s", 5000, &out) != 0) return;
                        const auto guest = wsm::runtime::parse_guest_epoch(out);
                        const int64_t host = static_cast<int64_t>(std::time(nullptr));
                        const auto fix = guest ? wsm::runtime::clock_fix_command(host, *guest) : std::nullopt;
                        if (!fix || wsm::runtime::guest_exec(g, *fix, 5000) != 0) return;
                        wsm::runtime::append_log(runtime_log, "clock: guest was " + std::to_string(host - *guest) + " s off, set from host\n");
                    }).detach();
            }
            const int64_t now = clock_ms(CLOCK_MONOTONIC);
            const bool setup_running = fs::exists(runtime.current().setup_running());
            // Settings > "Free memory when idle": shut macOS down 7 minutes after the idle pause.
            if (st != wsm::runtime::RtState::Paused) idle_paused_at = 0;
            else if (idle_paused_at && fs::exists(config_dir / "idle-shutdown")) {
                if (now - idle_paused_at > 7 * 60 * 1000 && !installer.busy() && !provisioner.busy() && !setup_running) {
                    idle_paused_at = 0;
                    runtime.resume(e);
                    if (guest_link.connected()) wsm::runtime::guest_exec(wsm::runtime::guest_ssh_for_root(wsm_root), "sudo shutdown -h now", 5000);
                    runtime.shutdown(e);
                    continue;
                }
            }
            // A runtime trying the virtio disk profile: keep it once macOS is up on it, or put SATA
            // back if it isn't up after 12 minutes (a hard disk boot can take 5).
            if (st == wsm::runtime::RtState::Running && runtime.profile_state() == "2-trial") {
                if (trial_since == 0) trial_since = now;
                if (guest_link.connected()) { runtime.confirm_disk_profile(true); trial_since = 0; }
                else if (now - trial_since > 12 * 60 * 1000) { runtime.confirm_disk_profile(false); trial_since = 0; }
            } else {
                trial_since = 0;
            }
            // Idle = no app window, no install or setup, nothing sent to the guest for a while.
            // P3 W7: open Mac windows hold it awake; without a display the streamer never runs, so 0.
            const int64_t keepalive = cli_keepalive_ms.load();
            const bool busy = wsm::runtime::runtime_busy(provisioner.busy(), installer.busy(), jobs.any_running() || ctx.guest_busy.load() > 0, ctx.extra_busy);
            const bool idle = wsm::runtime::runtime_idle_ready(st == wsm::runtime::RtState::Running, guest_link.connected(), streamer.window_count(), busy,
                                                               guest_link.quiet_ms(), keepalive ? now - keepalive : INT64_MAX) &&
                              fs::exists(runtime.current().ready_marker()) && !setup_running &&
                              !fs::exists(config_dir / "no-autopause");
            // P4: the maintenance compact (compact-pending) moves here with wsmd_routes_instances.cpp.
            if (wsm::runtime::idle_pause_due(idle_since, now, idle, app_sync_busy.load() > 0) && runtime.pause(e))
                idle_paused_at = clock_ms(CLOCK_MONOTONIC);
        }
    }).detach();

    // The guest app sync: apps that appear in macOS without Quince installing them (App Store
    // downloads, an installer run inside macOS) join the library; hidden-apps.txt stays off.
    // One start_builtin per round (it validates the path and quotes it; no guest name is ever
    // put in a shell string here).
    std::thread([&] {
        pthread_setname_np(pthread_self(), "wsmac-appsync");
        const fs::path hidden_file = config_dir / "hidden-apps.txt";
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(20));
            if (!guest_link.connected() || provisioner.busy() || installer.busy() ||
                fs::exists(runtime.current().setup_running()) || !fs::exists(runtime.current().ready_marker()))
                continue;
            std::string out;
            int rc;
            {   wsm::runtime::BusyGuard scan(app_sync_busy);   // released even if guest_exec throws
            rc = wsm::runtime::guest_exec(wsm::runtime::guest_ssh_for_root(wsm_root), wsm::runtime::kAppScanCommand, 30000, &out);
            }
            if (rc != 0) continue;
            wsm::runtime::AppSyncPlan plan;
            {
                // Under apps_mu, as /api/apps/remove adds to the file: no lost update.
                std::lock_guard<std::mutex> lk(apps_mu);
                std::set<std::string> hidden;
                std::ifstream in(hidden_file);
                for (std::string l; std::getline(in, l);) if (!l.empty()) hidden.insert(l);
                plan = wsm::runtime::plan_app_sync(out, hidden);
                if (plan.hidden_changed) {
                    std::string text;
                    for (const auto& h : plan.hidden) text += h + "\n";
                    wsm::core::write_secret_file(hidden_file, text);
                }
            }
            // One at a time; the rest next round. Under apps_mu with hidden-apps.txt read again (L-105).
            wsm::runtime::app_sync_start_next(plan, apps, apps_mu, hidden_file,
                                              [&](const std::string& path) { return installer.start_builtin(path, false); });
        }
    }).detach();

    while (!wsm::core::wait_for_stop_signal(std::chrono::seconds(1))) {}
    wsm::manager::write_quit_marker(quit_dir, getpid());   // also for a signal quit (systemctl stop)

    // Graceful exit. Finish a setup's cancel path first, then take no new request, then shut macOS
    // down properly (a kill marks its disk dirty and the next boot repairs it). Budget against the
    // unit's TimeoutStopSec=240: forwarder stop <= 2 s, guest link stop <= 6 s, the mounter never
    // waits, reims-ctl stop <= 180 s. A setup cancel (<= 60 s) and a long reims-ctl stop exclude each
    // other: the cancel path powers the VM off, so the stop after it is quick (worst case
    // 60 + 2 + 6 s, or 2 + 6 + 180 s).
    if (std::string err; provisioner.cancel(err)) {
        // shortcut: waits at most 60 s for the setup worker's cancel path; raise if T2 sees it cut short.
        for (int i = 0; i < 600 && provisioner.busy(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.stop();
    forwarder.stop();   // kills and reaps every forward (< 2 s) before its thread exits (I15)
    guest_link.stop();
    mounter.abandon();   // an in-flight mount (ssh, up to ~150 s) is killed by stop_child_processes
    if (runtime.pid()) {
        std::string err;
        if (!runtime.shutdown(err)) wsm::runtime::append_log(runtime_log, "quit: " + err + "\n");
    }
    // W2: every owned child (a share mount's ssh too) ends first, so streamer.stop() never waits on one.
    quitting.store(true);
    wsm::runtime::stop_child_processes();
    streamer.stop();
    // W1/W5: the host goes after its producer (the streamer) stopped and before the streamer object:
    // its reader threads call the streamer until ~WaylandHost joins them.
    desktop.disconnect();
    // The last step: the quit is over (L-326).
    std::error_code quit_ec;
    if (!quit_dir.empty()) fs::remove(wsm::manager::quit_marker_path(quit_dir), quit_ec);
    std::cout.flush();
    std::cerr.flush();
    // Detached handler and job threads hold references to main's locals: no destructor may run.
    _exit(0);
}
