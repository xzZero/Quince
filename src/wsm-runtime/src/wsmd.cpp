#include "wsm/child_processes.hpp"
#include "wsm/product.hpp"
#include "wsm/tray_icon.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/api_token.hpp"
#include "wsm/interop.hpp"
#include "wsm/port_forwarder.hpp"
#include "wsm/port_rules.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/http_server.hpp"
#include "wsm/single_instance.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsm/paths.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/compositor.hpp"
#include "wsm/services.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/shell_integration.hpp"
#include "wsm/protocol.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/webdav_server.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/diagnostic_output.hpp"
#include "wsm/reims_contract.hpp"
#include "wsm/log_file.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/usb_passthrough.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/guest_clock.hpp"
#include "wsm/updater.hpp"
#include "wsm/version.hpp"
#include "wsm/vm_guest_detect.hpp"
#include <shobjidl.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winioctl.h>
#include <intrin.h>
#include <cstring>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <cctype>
#include <random>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

std::string read_file_text(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Tray clicks and console Ctrl+C / close land here; main's loop is the only place that acts.
std::atomic<int> g_tray_request{-1};

void request_tray_action(wsm::runtime::TrayAction action) {
    // L-326: from the Quit request until this process exits (the handle is never closed), a
    // Manager started meanwhile sees the event and waits instead of exiting silently.
    if (action == wsm::runtime::TrayAction::Quit) {
        static const HANDLE quitting = CreateEventW(nullptr, TRUE, FALSE, wsm::product::kQuittingEvent);
        (void)quitting;
    }
    g_tray_request.store(static_cast<int>(action));
}

// Ctrl+C, Ctrl+Break and closing the console take the tray's Quit path (TD-14).
BOOL WINAPI console_ctrl_handler(DWORD) {
    request_tray_action(wsm::runtime::TrayAction::Quit);
    return TRUE;
}

// The macOS runtime must stay invisible: any top-level window owned by this install's QEMU is
// hidden. WSM's QEMU (same image name, other path) is left alone.
void hide_runtime_windows_once(const std::filesystem::path& qemu) {
    std::vector<DWORD> pids = wsm::runtime::processes_running_executable(qemu);
    if (pids.empty()) return;
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        auto* v = reinterpret_cast<std::vector<DWORD>*>(l);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        // SW_HIDE would stall reims-vgpu's swapchain and freeze the guest's display, so the window
        // stays rendered but off-screen, out of the taskbar and Alt+Tab, and click-through.
        for (DWORD p : *v) if (p == pid) {
            wchar_t cls[64]{}; GetClassNameW(h, cls, 64);
            if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0) continue;
            RECT r{}; GetWindowRect(h, &r);
            LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) && r.left <= -30000) continue;  // already parked
            ex = (ex | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT) & ~WS_EX_APPWINDOW;
            SetWindowLongPtrW(h, GWL_EXSTYLE, ex);
            SetWindowPos(h, HWND_BOTTOM, -32000, -32000, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&pids));
}

} // namespace

struct WindowStreamerHook { wsm::runtime::WindowStreamer* streamer; wsm::runtime::RuntimeHost* runtime; };
std::atomic<WindowStreamerHook*> g_end_hook{nullptr};  // set by the session-watcher thread

LRESULT CALLBACK end_session_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_QUERYENDSESSION) {
        ShutdownBlockReasonCreate(h, L"Closing your Mac apps safely");
        return TRUE;
    }
    WindowStreamerHook* hook = g_end_hook.load();
    if (msg == WM_ENDSESSION && wp && hook) {
        auto st = hook->runtime->status().state;
        if (st == wsm::runtime::RtState::Paused) { std::string e; hook->runtime->resume(e); Sleep(1500); }
        if (st == wsm::runtime::RtState::Running || st == wsm::runtime::RtState::Paused) {
            hook->streamer->quick("sync; sudo shutdown -h now", nullptr, 8000);
            for (int i = 0; i < 90 && hook->runtime->status().pid; ++i) Sleep(500);   // up to 45 s
        }
        ShutdownBlockReasonDestroy(h);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int main() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-main");   // P5 H1
    // A second wsmacd steps back before any side effect: no registry, file or port writes (TD-11).
    const wsm::core::SingleInstance one_daemon(wsm::product::kDaemonMutex);
    if (!one_daemon.acquired()) {
        std::cerr << "[wsmd] WSMac Runtime Daemon is already running\n";
        return 0;
    }
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    if (!wsm::runtime::initialize_child_processes()) return 1;

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[wsmd] WSAStartup failed\n";
        return 1;
    }

    const std::string wsm_root = wsm::core::resolve_wsm_root();

    // The API: only clients holding the per-install token, on 127.0.0.1 with the expected
    // Host and Origin, are served (TD-01, TD-40). The token file is created here. The port is
    // bound before any thread starts, so a failed bind leaves nothing running (TD-11); routes
    // are added below and requests are served from server.start().
    const auto api_token = wsm::core::load_or_create_api_token(wsm_root);
    if (!api_token) {
        std::cerr << "[wsmd] Cannot create or read the API token in " << wsm::core::api_token_path(wsm_root).string() << "\n";
        return 1;
    }
    wsm::http::ApiRouter router(*api_token, wsm::product::kApiPort);
    wsm::http::HttpServer server(router);
    std::string listen_err;
    if (!server.listen(wsm::product::kApiPort, listen_err)) {
        std::cerr << "[wsmd] " << listen_err << "\n";
        return 1;
    }
    // Setup's payload holds the runtime password in plain text (Recovery needs it). Outside a
    // running setup nobody needs it: remove what an interrupted setup left behind (TD-10).
    if (!std::filesystem::exists(wsm_root + "\\runtime\\config\\setup-running")) {
        std::error_code payload_ec;
        std::filesystem::remove_all(wsm_root + "\\cache\\tmp\\wsm-payload", payload_ec);
    }
    // No instance job survives a restart: remove maintenance markers a crash left (security review L3).
    {
        std::error_code mark_ec, rm_ec;
        const std::filesystem::path config_dir = std::filesystem::path(wsm_root) / "runtime" / "config";
        std::filesystem::remove(config_dir / "maintenance-running", mark_ec);
        for (std::filesystem::directory_iterator it(config_dir / "instances", mark_ec), end; !mark_ec && it != end; it.increment(mark_ec))
            std::filesystem::remove(it->path() / "maintenance-running", rm_ec);
    }
    // Keep existing installations on their legacy registry; isolate new installations so
    // another copy's default instance cannot block creation or be accidentally controlled.
    if (!GetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", nullptr, 0) &&
        wsm::runtime::should_isolate_reims_registry(wsm_root)) {
        const auto registry_dir = std::filesystem::path(wsm_root) / "runtime" / "config" / "reims-ctl";
        std::error_code ec;
        std::filesystem::create_directories(registry_dir, ec);
        if (ec || !SetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", registry_dir.string().c_str())) {
            std::cerr << "[wsmd] Failed to configure the isolated runtime registry\n";
            return 1;
        }
    }
    const std::string ui_dir = std::filesystem::exists(wsm_root + "\\src\\wsm-manager\\index.html")
        ? (wsm_root + "\\src\\wsm-manager")
        : (wsm_root + "\\ui");

    wsm::runtime::set_active_instance(wsm::runtime::default_instance(wsm_root));
    wsm::runtime::Provisioner provisioner(wsm_root);
    // P3 I3: start on the default instance (runtime\config\default-instance, else kVmName).
    wsm::runtime::RuntimeHost runtime(wsm_root, wsm::runtime::default_instance(wsm_root));
    // TD-07: one --version check at startup. Missing blocks setup (503); a mismatch is only logged.
    if (runtime.check_reims_ctl() == wsm::runtime::ReimsVersion::Mismatch)
        wsm::runtime::append_log(wsm_root + "\\logs\\runtime.log", std::string("warning: reims-ctl is not the version WSMac expects (") +
                                 wsm::runtime::kReimsCtlVersion + "); see docs/reims-ctl-contract.md\n");
    wsm::compositor::RootlessCompositor compositor;
    wsm::services::ClipboardBridge clipboard;
    wsm::runtime::AppRegistry apps(wsm::runtime::instance_apps_file(runtime.current()));   // L-319
    apps.load();

    // Mac app windows on the Windows desktop (window list over SSH, pixels and input over QMP).
    wsm::runtime::WindowStreamer streamer(compositor, wsm_root);
    // Guest ports listened on by the user are forwarded to 127.0.0.1 on Windows (P2 E2).
    std::mutex forward_log_mu;
    wsm::runtime::PortForwarder forwarder(
        [&]() -> std::optional<wsm::runtime::GuestSsh> { return wsm::runtime::guest_ssh_for_root(wsm_root); },
        wsm::runtime::spawn_owned_ssh, [&] { return streamer.watching(); },
        [] { return wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()); },
        [&](const std::string& line) {
            std::lock_guard<std::mutex> l(forward_log_mu);
            std::ofstream(wsm_root + "\\logs\\port-forward.log", std::ios::app) << line << "\n";
        },
        [](uint16_t port) { return wsm::runtime::tcp_port_free(port); });
    forwarder.start();
    std::mutex apps_mu;  // the registry is shared by HTTP requests and the installer thread
    wsm::runtime::AppInstaller installer(wsm_root, runtime, streamer, apps, apps_mu);
    wsm::runtime::Updater updater(wsm_root);
    // Update checks: first a few minutes after start (never competing with a cold boot), then
    // the updater's own once-a-day rule; automatic installs only while macOS is stopped.
    std::thread([&] {
        Sleep(3 * 60 * 1000);
        for (;;) {
            const bool stopped = runtime.status().pid == 0 && !provisioner.busy() && !installer.busy() &&
                                 !std::filesystem::exists(wsm_root + "\\runtime\\config\\setup-running");
            updater.tick(stopped);
            Sleep(10 * 60 * 1000);
        }
    }).detach();

    // KB-1 [keyboard]: to the key path and the compositor's system-key hook. Read at start, again
    // when an app window gets focus (a hand edit of .wsmacconfig), and given by Settings at once.
    const auto apply_keyboard = [&](const wsm::runtime::KeyboardMap& k) {
        streamer.set_keyboard(k);
        compositor.set_capture_system_keys(k.capture_system_keys);
    };
    // B-6 [input] scrollDirection: read and given at the same times as [keyboard].
    const auto apply_input_config = [&] {
        const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
        apply_keyboard(cfg.keyboard);
        streamer.set_natural_scroll(cfg.scroll_natural);
    };
    wsm::compositor::InputCallbacks input_cbs{};
    input_cbs.on_key = [&](const wsm::proto::InputKeyEvent& ev) {
        streamer.on_key(ev);
    };
    input_cbs.on_mouse_move = [&](const wsm::proto::InputMouseMoveEvent& ev) {
        streamer.on_mouse_move(ev);
    };
    input_cbs.on_mouse_button = [&](const wsm::proto::InputMouseButtonEvent& ev) {
        streamer.on_mouse_button(ev);
    };
    input_cbs.on_scroll = [&](const wsm::proto::InputScrollEvent& ev) {
        streamer.on_scroll(ev);
    };
    input_cbs.on_window_action = [&](const wsm::proto::WindowActionEvent& ev) {
        if (ev.action == static_cast<uint32_t>(wsm::proto::WindowActionKind::Focus))
            apply_input_config();
        streamer.on_window_action(ev);
    };

    input_cbs.hit_caption = [&](uint64_t id, int x, int y) { return streamer.hit_caption(id, x, y); };
    input_cbs.on_files_dropped = [&](uint64_t id, const std::vector<std::wstring>& paths) { streamer.open_dropped_files(id, paths); };
    input_cbs.on_focus_lost = [&](uint64_t) { streamer.on_focus_lost(); };
    input_cbs.on_resize = [&](uint64_t id, int phase, int edge, int x, int y, int w, int h) {
        streamer.on_resize_drag(id, phase, edge, x, y, w, h);
    };

    // Settings > "Mac app size": "auto" (default) follows Windows' display scaling of the
    // primary monitor (150 % -> 1.5x), else a fixed percentage. Mac apps used to show at 100 %
    // on 150 %/200 % displays, with text far too small to read.
    auto ui_scale_setting = [&]() {
        std::ifstream f(wsm_root + "\\runtime\\config\\ui-scale");
        std::string v; std::getline(f, v);
        while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
        return v.empty() ? std::string("auto") : v;
    };
    auto apply_ui_scale = [&]() {
        const std::string v = ui_scale_setting();
        float k = 0;
        if (v != "auto") k = static_cast<float>(std::atoi(v.c_str())) / 100.0f;
        if (k < 1.0f || k > 3.0f) {
            const UINT dpi = GetDpiForSystem();
            k = dpi > 96 ? std::round(dpi / 96.0f * 4.0f) / 4.0f : 1.0f;   // nearest 25 %
        }
        compositor.set_ui_scale(k);
    };

    std::string err;
    if (compositor.start(input_cbs, err)) {
        std::cout << "[wsmd] DirectComposition compositor ready on " << compositor.gpu_adapter_name() << "\n";
    } else {
        std::cerr << "[wsmd] Compositor warning: " << err << "\n";
    }
    // After start(): the compositor makes the process per-monitor DPI-aware, before which
    // GetDpiForSystem() always reports 96 (100 %).
    apply_ui_scale();
    apply_input_config();

    // Shared clipboard: Windows <-> the Mac apps (text), unless turned off in Settings (TD-35).
    clipboard.set_enabled(!std::filesystem::exists(std::filesystem::path(wsm_root) / "runtime" / "config" / "clipboard-off"));
    clipboard.start([&](const std::string& text) { streamer.set_guest_clipboard(text); });
    streamer.set_on_guest_clipboard([&](const std::string& text) { clipboard.set_host_text(text); });

    // (The old in-guest agent bridge isn't started: windows, input and launching go through the
    // streamer, and nothing listens on the agent port, so it only spun reconnecting.)
    streamer.start();

    // The Windows drives in macOS (~/Windows/C, ~/Windows/D ...), like WSL's /mnt/c. A random
    // token, made once per PC, is the only way in; off when runtime\config\share-off exists.
    const std::string share_token_file = wsm_root + "\\runtime\\config\\share-token";
    std::string share_token;
    {
        std::ifstream in(share_token_file);
        std::getline(in, share_token);
        bool good = share_token.size() == 32;
        for (char c : share_token) good = good && std::isxdigit(static_cast<unsigned char>(c));
        if (!good) {
            std::random_device rd;
            static const char* hex = "0123456789abcdef";
            share_token.clear();
            for (int i = 0; i < 32; ++i) share_token.push_back(hex[rd() % 16]);
            std::filesystem::create_directories(wsm_root + "\\runtime\\config");
            std::ofstream(share_token_file, std::ios::trunc) << share_token << "\n";
        }
    }
    wsm::runtime::WebDavServer share(wsm::product::kWebDavPort, share_token);
    const std::string share_off_file = wsm_root + "\\runtime\\config\\share-off";
    // The shares the user chose in Settings; by default only the shared folder, never a whole
    // drive (TD-06, owner's policy of 2026-12-07). The default folder is made when it is shared.
    {
        const std::filesystem::path data_root(wsm_root);
        const auto folder = wsm::runtime::default_share_folder(data_root);
        for (const auto& e : wsm::runtime::load_shares(data_root)) {
            std::error_code fec;
            if (e.path == folder && e.access != wsm::runtime::DriveAccess::Off) std::filesystem::create_directories(folder, fec);
        }
    }
    share.set_policy([data_root = std::filesystem::path(wsm_root)] {
        return wsm::runtime::effective_shares(wsm::runtime::load_shares(data_root));
    });
    {
        // H5: tokens, the runtime, WSMac's own binaries and autostart folders, never shared.
        std::wstring self(32768, L'\0');
        self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
        share.set_protected_paths(wsm::runtime::share_protected_paths(
            std::filesystem::path(wsm_root), std::filesystem::path(self).parent_path(), std::filesystem::path(ui_dir)));
    }
    {
        std::string serr;
        bool on = !std::filesystem::exists(share_off_file);
        share.set_enabled(on);
        streamer.set_share_list([&share] { return share.shares(); });
        if (share.start(serr)) streamer.set_share(share.guest_url(), on);
        else std::fprintf(stderr, "[wsmd] Windows folders not shared: %s\n", serr.c_str());
    }

    const std::string auto_start_file = wsm_root + "\\runtime\\config\\auto-start";
    const auto configure_startup = [&](bool enabled) {
        wchar_t me[MAX_PATH]{}; GetModuleFileNameW(nullptr, me, MAX_PATH);
        const std::string launcher = std::filesystem::path(me).parent_path().string() + "\\wsmaclaunch.exe";
        const std::string expected = "\"" + launcher + "\" --background";
        const std::string run_value = std::filesystem::path(wsm::product::kRunValueName).string();
        HKEY run{};
        if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                            KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &run, nullptr) != ERROR_SUCCESS) return false;
        LONG result = ERROR_SUCCESS;
        if (enabled) {
            result = RegSetValueExA(run, run_value.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(expected.c_str()),
                                    static_cast<DWORD>(expected.size() + 1));
        } else {
            char value[4096]{}; DWORD type = 0, size = sizeof(value);
            if (RegQueryValueExA(run, run_value.c_str(), nullptr, &type, reinterpret_cast<BYTE*>(value), &size) == ERROR_SUCCESS &&
                type == REG_SZ && size > 0 && size < sizeof(value) && _stricmp(value, expected.c_str()) == 0)
                result = RegDeleteValueA(run, run_value.c_str());
        }
        RegCloseKey(run);
        return result == ERROR_SUCCESS;
    };
    // Register file associations; automatic startup is an explicit user preference.
    {
        wchar_t me[MAX_PATH]{};
        GetModuleFileNameW(nullptr, me, MAX_PATH);
        std::string bin = std::filesystem::path(me).parent_path().string();
        std::string launcher = bin + "\\wsmaclaunch.exe";
        std::string assoc_err;
        wsm::runtime::register_windows_shell_associations(launcher, assoc_err);
        configure_startup(std::filesystem::exists(auto_start_file));
    }

    std::atomic<bool> app_scan_busy{false};
    std::atomic<uint64_t> foreground_requests{0};
    std::atomic<int64_t> cli_keepalive_ms{0};

    // Keeps the runtime warm, like a phone keeps apps in memory: boot it in the background once
    // (so the first app opens in seconds, not minutes), and pause it (vCPUs stopped, no CPU use)
    // after a few minutes with no app window open. Opening an app resumes it instantly.
    std::thread([&] {
        SetThreadDescription(GetCurrentThread(), L"wsmac-supervise");
        Sleep(3000);
        std::string e;
        // Only a runtime that finished setup; a half-set-up one belongs to setup.
        if (std::filesystem::exists(auto_start_file) && runtime.status().state != wsm::runtime::RtState::NotInstalled &&
            std::filesystem::exists(runtime.current().ready_marker()))
            runtime.ensure_running(e);
        int64_t idle_since = 0;
        int64_t idle_paused_at = 0;   // when the idle rule below paused the runtime
        // P4 E1: a paused or suspended VM keeps its old time; set the guest clock from the host's
        // after a resume, or when the host slept (wall clock ran ahead of the unbiased one).
        auto prev_st = runtime.status().state;
        const auto clocks = [] {
            FILETIME ft{};
            GetSystemTimeAsFileTime(&ft);
            ULONGLONG unbiased = 0;
            QueryUnbiasedInterruptTime(&unbiased);
            return std::pair<int64_t, int64_t>(static_cast<int64_t>(((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000),
                                               static_cast<int64_t>(unbiased / 10000));
        };
        auto last_clocks = clocks();
        wsm::runtime::PortRuleSync port_rule_sync;   // B-5: manual port rules, once per QEMU process
        for (;;) {
            Sleep(5000);
            const auto rs = runtime.status();
            auto st = rs.state;
            port_rule_sync.tick(rs.pid, rs.instance, wsm::runtime::runtime_ssh_port(wsm_root, rs.instance),
                                [] { return wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).port_rules; },
                                wsm::runtime::runtime_hmp(runtime), wsm::runtime::port_rule_free,
                                [&](const std::string& line) {
                                    std::lock_guard<std::mutex> l(forward_log_mu);
                                    std::ofstream(wsm_root + "\\logs\\port-forward.log", std::ios::app) << line << "\n";
                                });
            {
                const auto c = clocks();
                const bool slept = wsm::runtime::host_slept(c.first - last_clocks.first, c.second - last_clocks.second);
                last_clocks = c;
                const bool resumed = prev_st == wsm::runtime::RtState::Paused && st == wsm::runtime::RtState::Running;
                prev_st = st;
                if ((resumed || slept) && st == wsm::runtime::RtState::Running && streamer.watching())
                    std::thread([&streamer, wsm_root] {
                        std::string out;
                        if (streamer.quick("date -u +%s", &out, 5000, false) != 0) return;
                        const auto guest = wsm::runtime::parse_guest_epoch(out);
                        const int64_t host = static_cast<int64_t>(std::time(nullptr));
                        const auto fix = guest ? wsm::runtime::clock_fix_command(host, *guest) : std::nullopt;
                        if (!fix || streamer.quick(*fix, nullptr, 5000, false) != 0) return;
                        wsm::runtime::append_log(wsm_root + "\\logs\\runtime.log",
                                                 "clock: guest was " + std::to_string(host - *guest) + " s off, set from host\n");
                    }).detach();
            }
            // Settings > "Free memory when idle": a pause keeps macOS's memory reserved; on PCs
            // with little RAM the user can have WSM shut macOS down instead, 10 minutes after it
            // went idle (an app then opens with a cold start).
            if (st != wsm::runtime::RtState::Paused) idle_paused_at = 0;
            else if (idle_paused_at && std::filesystem::exists(wsm_root + "\\runtime\\config\\idle-shutdown")) {
                const int64_t tnow = static_cast<int64_t>(GetTickCount64());
                if (tnow - idle_paused_at > 7 * 60 * 1000 && !installer.busy() && !provisioner.busy() &&
                    !std::filesystem::exists(wsm_root + "\\runtime\\config\\setup-running")) {
                    idle_paused_at = 0;
                    runtime.resume(e);
                    if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                    runtime.shutdown(e);
                    continue;
                }
            }
            {
                // A runtime trying the virtio disk profile: keep it once macOS is up on it, or put
                // SATA back if it isn't up after 12 minutes (a hard disk boot can take 5).
                static int64_t trial_since = 0;
                int64_t tnow = static_cast<int64_t>(GetTickCount64());
                if (st == wsm::runtime::RtState::Running && runtime.profile_state() == "2-trial") {
                    if (trial_since == 0) trial_since = tnow;
                    if (streamer.watching()) { runtime.confirm_disk_profile(true); trial_since = 0; }
                    else if (tnow - trial_since > 12 * 60 * 1000) { runtime.confirm_disk_profile(false); trial_since = 0; }
                } else {
                    trial_since = 0;
                }
            }
            int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            // Idle = no app window, no install or setup, nothing sent to the runtime for a while
            // (a launch or install step in flight counts as activity). A file switches it off.
            bool idle = wsm::runtime::runtime_idle_ready(st == wsm::runtime::RtState::Running,
                        streamer.desktop_ready(), streamer.window_count(),
                        installer.busy() || provisioner.busy() || app_scan_busy.load() || streamer.launching() ||
                            forwarder.active(),   // a forwarded dev server counts as use
                        now - streamer.last_activity_ms(),
                        [&] { const int64_t k = cli_keepalive_ms.load(); return k ? now - k : INT64_MAX; }()) &&
                        std::filesystem::exists(runtime.current().ready_marker()) &&
                        !std::filesystem::exists(wsm_root + "\\runtime\\config\\setup-running") &&
                        !std::filesystem::exists(wsm_root + "\\runtime\\config\\no-autopause");
            if (!idle) { idle_since = 0; continue; }
            if (idle_since == 0) idle_since = now;
            if (now - idle_since > 3 * 60 * 1000) {
                idle_since = 0;
                const std::string pending = wsm_root + "\\runtime\\config\\compact-pending";
                const bool requested = wsm::runtime::compact_requested(read_file_text(pending));
                static int compact_tries = 0;
                if (requested && ++compact_tries > 3) {
                    std::error_code rec;   // didn't work 3 times: stop trying, keep the runtime as is
                    std::filesystem::remove(pending, rec);
                }
                if (requested && std::filesystem::exists(pending)) {
                    const auto activity = foreground_requests.load();
                    // Explicit Settings request: give the disk's free space back. Zero the
                    // free space only when QEMU stores zero writes as nothing (else the image would
                    // grow to its full size), then shut down, rewrite the image, start again.
                    std::string qb;
                    bool zeroes = runtime.qmp("{\"execute\":\"query-block\"}", qb, 5000) &&
                                  (qb.find("\"detect_zeroes\": \"on\"") != std::string::npos ||
                                   qb.find("\"detect_zeroes\":\"on\"") != std::string::npos);
                    if (zeroes && streamer.copy_to_guest(wsm_root + "\\src\\wsm-guest\\agent\\wsm-shrink.sh",
                                                         "Library/Caches/WSM/wsm-shrink.sh"))
                        streamer.guest_exec("zsh ~/Library/Caches/WSM/wsm-shrink.sh", nullptr, 40 * 60 * 1000);
                    if (wsm::runtime::maintenance_can_shutdown(activity, foreground_requests.load(),
                            streamer.desktop_ready(), streamer.window_count(), installer.busy() || provisioner.busy() || streamer.launching())) {
                        if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                        runtime.shutdown(e);
                        uint64_t b0 = 0, b1 = 0;
                        if (zeroes && runtime.compact(e, &b0, &b1)) {
                            std::error_code rec;
                            std::filesystem::remove(pending, rec);
                            std::ofstream(wsm_root + "\\runtime\\config\\compact-last")
                                << (b0 >> 20) << " MB -> " << (b1 >> 20) << " MB\n";
                        }
                        runtime.ensure_running(e);   // also applies WSMac's QEMU options first
                    }
                    continue;
                }
                if (runtime.pause(e)) idle_paused_at = static_cast<int64_t>(GetTickCount64());
            }
        }
    }).detach();

    // Apps that appear in macOS without WSM installing them (App Store downloads, an installer
    // run inside macOS) join the library, Start menu and Desktop by themselves. Apps the user
    // took off the library (hidden-apps.txt) stay off.
    std::thread([&] {
        const std::string hidden_file = wsm_root + "\\runtime\\config\\hidden-apps.txt";
        for (;;) {
            Sleep(20000);
            if (!streamer.watching() || streamer.setup_active() || installer.busy() ||
                !std::filesystem::exists(runtime.current().ready_marker()))
                continue;
            struct ScanActivity {
                std::atomic<bool>& busy;
                explicit ScanActivity(std::atomic<bool>& b) : busy(b) { busy.store(true); }
                ~ScanActivity() { busy.store(false); }
            } scan_activity(app_scan_busy);
            std::string out;
            if (streamer.quick("(setopt null_glob; for a in /Applications/*.app /Applications/*/*.app; do [ -L \"$a\" ] && continue; "
                               "i=$(defaults read \"$a/Contents/Info\" CFBundleIdentifier 2>/dev/null) && echo \"APP|$i|$a\"; "
                               "done) 2>/dev/null; true", &out, 30000, false) != 0)
                continue;
            std::set<std::string> hidden;
            {
                std::ifstream in(hidden_file);
                for (std::string l; std::getline(in, l);) if (!l.empty()) hidden.insert(l);
            }
            {
                // Hidden entries of apps no longer in macOS (removal finished) are dropped, so a
                // later App Store download of the same app shows up again. Apple's stay hidden.
                std::set<std::string> present, keep;
                std::istringstream ls(out);
                for (std::string l; std::getline(ls, l);) {
                    size_t bar = l.rfind("APP|", 0) == 0 ? l.find('|', 4) : std::string::npos;
                    if (bar != std::string::npos) present.insert(l.substr(4, bar - 4));
                }
                for (auto& h : hidden) if (h.rfind("com.apple.", 0) == 0 || present.count(h)) keep.insert(h);
                if (keep.size() != hidden.size()) {
                    std::ofstream o(hidden_file, std::ios::trunc);
                    for (auto& h : keep) o << h << "\n";
                    hidden.swap(keep);
                }
            }
            // Seed built-in apps, including the manager's System Apps folder. Respect removals;
            // the regular installer imports their real icons and creates the normal shortcuts.
            out = "APP|com.apple.Safari|/Applications/Safari.app\n"
                  "APP|com.apple.AppStore|/System/Applications/App Store.app\n" + out;
            out += "APP|com.apple.finder|/System/Library/CoreServices/Finder.app\n"
                   "APP|com.apple.systempreferences|/System/Applications/System Settings.app\n"
                   "APP|com.apple.Console|/System/Applications/Utilities/Console.app\n"
                   "APP|com.apple.DiskUtility|/System/Applications/Utilities/Disk Utility.app\n";
            std::istringstream lines(out);
            for (std::string l; std::getline(lines, l);) {
                if (!l.empty() && l.back() == '\r') l.pop_back();
                if (l.rfind("APP|", 0) != 0) continue;
                size_t bar = l.find('|', 4);
                if (bar == std::string::npos) continue;
                std::string id = l.substr(4, bar - 4), path = l.substr(bar + 1);
                if (id.empty() || hidden.count(id)) continue;
                wsm::runtime::AppBundleInfo known;
                bool have;
                { std::lock_guard<std::mutex> lk(apps_mu); have = apps.find(id, known); }
                if (have) continue;
                if (installer.start_builtin(path, false)) break;   // one at a time; the rest next round
            }
        }
    }).detach();

    // Keep the macOS runtime invisible: hide any window QEMU or the GPU library opens.
    // The moment a runtime window is created or shown (an event hook), so macOS's screen never
    // flashes up while it boots; the poll stays as a safety net.
    // Static so the captureless WinEvent callback can reach it.
    static const std::filesystem::path runtime_qemu = wsm::runtime::runtime_qemu_executable(wsm_root);
    std::thread([] {
        SetThreadDescription(GetCurrentThread(), L"wsmac-winevent");
        auto proc = [](HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD) {
            if (obj != OBJID_WINDOW || !h || GetAncestor(h, GA_ROOT) != h) return;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (wsm::runtime::process_runs_executable(pid, runtime_qemu)) hide_runtime_windows_once(runtime_qemu);
        };
        SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr, proc, 0, 0,
                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    }).detach();
    std::thread([] { SetThreadDescription(GetCurrentThread(), L"wsmac-hide-poll"); for (;;) { hide_runtime_windows_once(runtime_qemu); Sleep(400); } }).detach();

    // Windows shutting down or restarting: shut macOS down properly first. Killing it mid-flight
    // marks its disk dirty, and the next start then spends many minutes checking the disk.
    std::thread([&] {
        static WindowStreamerHook hook{&streamer, &runtime};
        g_end_hook.store(&hook);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = end_session_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = wsm::product::kSessionWatcherClass;
        RegisterClassExW(&wc);
        // A hidden top-level window: only those receive WM_QUERYENDSESSION.
        HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"WSMac", WS_POPUP, 0, 0, 0, 0,
                                 nullptr, nullptr, wc.hInstance, nullptr);
        (void)h;
        SetProcessShutdownParameters(0x3FF, 0);   // be asked early, while the network is still up
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    }).detach();

    const std::string interop_token = wsm::runtime::load_or_create_interop_token(wsm_root);
    if (interop_token.empty()) std::cerr << "[wsmd] Cannot create the interop token; guest interop is off\n";
    wsm::runtime::JobRunner jobs;
    wsm::runtime::WsmdContext routes_ctx{wsm_root, ui_dir, provisioner, runtime, compositor, clipboard, apps, apps_mu,
                                         streamer, installer, updater, share, share_off_file, auto_start_file,
                                         foreground_requests, cli_keepalive_ms, interop_token, jobs, configure_startup, ui_scale_setting, apply_ui_scale,
                                         [&] { return forwarder.forwarded(); }};
    routes_ctx.apply_keyboard = apply_keyboard;
    routes_ctx.apply_scroll = [&](bool natural) { streamer.set_natural_scroll(natural); };
    routes_ctx.request_quit = [] { request_tray_action(wsm::runtime::TrayAction::Quit); };   // P5 Q1
    wsm::runtime::register_wsmd_routes(router, routes_ctx);
    server.start();

    std::cout << "[wsmd] WSMac Runtime Daemon listening on http://127.0.0.1:" << wsm::product::kApiPort << "\n";

    wsm::runtime::TrayIcon tray;
    tray.start([](wsm::runtime::TrayAction action) { request_tray_action(action); });

    // The Quit branch is the only exit: it ends with ExitProcess (TD-14).
    for (;;) {
        const auto tray_action = g_tray_request.exchange(-1);
        if (tray_action == static_cast<int>(wsm::runtime::TrayAction::Open)) {
            wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
            const auto manager = std::filesystem::path(executable).parent_path() / "WsmacManager.exe";
            ShellExecuteW(nullptr, L"open", manager.c_str(), nullptr, manager.parent_path().c_str(), SW_SHOWNORMAL);
        } else if (tray_action == static_cast<int>(wsm::runtime::TrayAction::StopRuntime)) {
            if (!provisioner.busy()) {
                if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                std::string stop_error; runtime.shutdown(stop_error);
            }
        } else if (tray_action == static_cast<int>(wsm::runtime::TrayAction::Quit)) {
            // Finish normal guest shutdown when possible. During setup stop only our
            // supervised children; the image, partial downloads and disk stay on disk.
            if (!provisioner.busy()) {
                if (streamer.watching()) streamer.quick("sudo shutdown -h now", nullptr, 5000);
                std::string stop_error; runtime.shutdown(stop_error);
            }
            forwarder.stop();
            wsm::runtime::stop_child_processes();
            // A VM can predate this daemon (hot-swap). Its verified QMP endpoint is
            // installation-local; never terminate QEMU processes by their name.
            if (runtime.status().pid) {
                std::string reply;
                wsm::core::QmpUnixClient(runtime.qmp_socket()).execute("{\"execute\":\"quit\"}", reply, 3000);
            }
            HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
            wchar_t self[32768]{}; GetModuleFileNameW(nullptr, self, 32768);
            const auto manager = std::filesystem::path(self).parent_path() / "WsmacManager.exe";
            if (snapshot != INVALID_HANDLE_VALUE && Process32FirstW(snapshot, &entry)) do {
                if (_wcsicmp(entry.szExeFile, wsm::product::kManagerExe) != 0 ||
                    !wsm::runtime::process_runs_executable(entry.th32ProcessID, manager)) continue;
                // L-326: a Manager started during this quit waits for it and then starts WSMac again.
                const auto waiting = wsm::core::manager_waiting_name(entry.th32ProcessID);
                if (wsm::core::event_exists(waiting)) continue;
                HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, entry.th32ProcessID);
                if (!process) continue;
                EnumWindows([](HWND window, LPARAM pid) -> BOOL {
                    DWORD owner = 0; GetWindowThreadProcessId(window, &owner);
                    if (owner == static_cast<DWORD>(pid)) PostMessageW(window, WM_CLOSE, 0, 0);
                    return TRUE;
                }, entry.th32ProcessID);
                if (WaitForSingleObject(process, 3000) == WAIT_TIMEOUT && !wsm::core::event_exists(waiting) &&
                    wsm::runtime::process_runs_executable(entry.th32ProcessID, manager)) TerminateProcess(process, 0);
                CloseHandle(process);
            } while (Process32NextW(snapshot, &entry));
            if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
            tray.stop(); server.stop();
            // Setup workers may be unwinding after their child process exits. Exit as
            // one process rather than destroy objects still captured by those workers.
            ExitProcess(0);
        }
        Sleep(250);
    }
}
