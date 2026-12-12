#pragma once
// WindowStreamer — puts each macOS app window on the Linux desktop as its own Wayland window.
//
// macOS runs as a hidden runtime. Nothing is compiled or installed inside it for this:
//   - Window list: one long-lived SSH session runs a small JXA script in the runtime that
//     reports on-screen app windows (CGWindowListCopyWindowInfo: bounds need no TCC grant).
//     Every line is untrusted (parse_watch_line caps it).
//   - Pixels: QEMU's VNC server on a unix socket (or a QMP screendump), each window's rectangle
//     cropped out and handed to a desktop::WindowSink (WaylandHost) as its own toplevel or popup.
//   - Input: pointer and key events on those windows are mapped back to runtime screen
//     coordinates and injected over QMP (input-send-event), so the app receives them as HID input.
// Limits (honest): windows that overlap inside the runtime show whatever is on top there; titles
// are app names (L-331); the macOS menu bar shows as a popup on a title-bar hover (L-334).
#include "wsm/input_map.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/product.hpp"
#include "wsm/protocol.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/text_channel.hpp"
#include "wsm/uri_list.hpp"
#include "wsm/wayland_host.hpp"
#include "wsm/window_pixels.hpp"
#include "wsm/window_sink.hpp"

#include <sys/types.h>

#include <array>
#include <atomic>
#include <cassert>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <mutex>
#include <optional>
#include "wsm/clipboard_bridge.hpp"
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace wsm::runtime {

// One window of a W line (JXA: wid|pid|layer|x|y|w|h|owner|bundle), guest points.
struct GuestWinInfo { uint32_t wid, pid; int layer, x, y, w, h; std::string owner, bundle; };
struct WatchEvent { enum Kind { Screen, Setup, Windows, Keepalive, Clipboard, Disconnect, Bad } kind;
                    int w = 0, h = 0; bool setup = false; std::vector<GuestWinInfo> wins; std::string text; };
// One JXA line (WSM-architecture 5.5). Caps: line 1 MiB; <= 512 entries; w, h in 1..16384;
// x, y in -16384..16384; owner <= 256 bytes after sanitize_owner; bundle "" unless valid_bundle_id;
// C payload base64 that decodes to <= kClipboardMax bytes of valid UTF-8, else Bad.
// A C line may be longer than 1 MiB, up to the base64 of kClipboardMax bytes (else no clipboard
// over ~786 kB would ever arrive). An entry that breaks a field cap is dropped, the rest kept.
WatchEvent parse_watch_line(std::string_view line);
std::string sanitize_owner(std::string_view s);    // invalid UTF-8 -> U+FFFD, C0/C1/DEL -> ' ', format chars (bidi, zero-width) dropped, trimmed
std::string app_id_for(std::string_view bundle);   // "quince." + bundle when valid_desktop_bundle_id, else "quince.unknown"
// The system icons tar from the guest (wsm-system-icons.sh), unpacked in-process: only regular
// files named <valid_bundle_id>.png (an optional "./" prefix), at most 8 MiB, starting with the PNG
// signature, land in dir (O_NOFOLLOW). Links, folders, pax headers and other names are skipped.
// Returns the number of icons written, or -1 for a malformed archive.
int extract_icon_tar(std::string_view tar, const std::filesystem::path& dir);
// The names the streamer's threads get (pthread_setname_np: at most 15 bytes); P5 measures per thread.
inline constexpr std::array<const char*, 7> kStreamerThreadNames = {
    "wsmac-watch", "wsmac-capture", "wsmac-menubar", "wsmac-dump", "wsmac-vnc", "wsmac-input", "wsmac-setupgrd"};

// One item dropped on a macOS app window (L-110). share_guest: its path in a share ("" when no
// share covers it or sharing is off); name: its file name in UTF-8. Inside a share it opens in
// place; a file outside every share is first copied to ~/Downloads/WSM/<copy_name> (letters,
// digits and ".-_" kept, every other byte "_"). nullopt: a folder outside every share, or a name
// that is empty or dots only.
struct DropPlan {
    std::string open_path;   // for dq_home
    std::string copy_name;   // "" = no copy
};
inline std::optional<DropPlan> plan_drop(const std::string& share_guest, const std::string& name, bool is_dir) {
    if (!share_guest.empty()) return DropPlan{share_guest, {}};
    if (is_dir) return std::nullopt;
    std::string safe;
    for (char c : name) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    if (safe.find_first_not_of('.') == std::string::npos) return std::nullopt;   // "", ".", "..": would leave Downloads/WSM
    return DropPlan{"$HOME/Downloads/WSM/" + safe, safe};
}


// The guest command that opens the dropped items (args: " " + dq_home(path) each). Finder
// reveals them, any other app opens them; a bundle id with other characters is not used.
inline std::string drop_open_command(const std::string& bundle, const std::string& args) {
    bool ok = !bundle.empty();
    for (char c : bundle) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) ok = false;
    if (ok && bundle == "com.apple.finder") return "open -R" + args;
    if (ok) return "open -b " + bundle + args;
    return "open" + args;
}

// Quits a Mac app whose last window the user closed (TD-25): sends it AppleScript's quit, so it
// can show its "Save changes?" sheet and quit when the user answers. Never kills the app
// (L-117): when osascript fails (no Automation consent, timeout) the app keeps running and the
// quit is reported as not confirmed. osascript does not wait for the app (ignoring application
// responses), so its exit code only says whether macOS delivered the quit. Empty when the
// bundle id is outside [A-Za-z0-9.-_]{1,200}.
inline std::string graceful_quit_script(const std::string& bundle_id) {
    bool safe = !bundle_id.empty() && bundle_id.size() <= 200;
    for (char c : bundle_id)
        safe = safe && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_');
    if (!safe) return {};
    return "osascript -e \"ignoring application responses\" -e \"tell application id \\\"" + bundle_id +
           "\\\" to quit\" -e \"end ignoring\" >/dev/null 2>&1";
}
inline bool quit_request_confirmed(int exit_code) { return exit_code == 0; }
// Only on the user's explicit force quit (POST /api/apps/force-quit).
inline std::string force_quit_script(uint32_t pid) { return "kill -TERM " + std::to_string(pid); }

// Quits that macOS did not confirm, kept so the user can see them and force quit one.
// Not thread-safe; WindowStreamer locks it.
class QuitLedger {
public:
    struct Entry { uint32_t pid; std::string bundle; int64_t at_ms; };
    // shortcut: a guest pid could be reused within kKeepMs; acceptable for a user-confirmed
    // force quit, revisit if apps get restarted often under the same pid range.
    static constexpr int64_t kKeepMs = 10 * 60 * 1000;
    void add(uint32_t pid, const std::string& bundle, int64_t now_ms) {
        drop_expired(now_ms);
        for (auto& e : entries_) if (e.pid == pid) { e = {pid, bundle, now_ms}; return; }
        entries_.push_back({pid, bundle, now_ms});
    }
    std::vector<Entry> list(int64_t now_ms) { drop_expired(now_ms); return entries_; }
    // Removes and returns true when pid is listed and not expired.
    bool take(uint32_t pid, int64_t now_ms) {
        drop_expired(now_ms);
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->pid == pid) { entries_.erase(it); return true; }
        return false;
    }
private:
    void drop_expired(int64_t now_ms) {
        std::erase_if(entries_, [now_ms](const Entry& e) { return now_ms - e.at_ms > kKeepMs; });
    }
    std::vector<Entry> entries_;
};

// Window levels below the Dock's (20) are app windows: normal (0), floating panels (3),
// modal panels (8, e.g. Xcode's component chooser, password sheets), utility (19). They get
// native desktop behaviour. Menus (101), the status bar (25) and other system layers are
// transient. Treating every non-zero level as a menu made panels undraggable on Windows
// (dragged inside macOS instead, with the windows behind them flickering).
inline bool app_layer(int layer) { return layer >= 0 && layer < 20; }

// One macOS window as the streamer tracks it (guarded by WindowStreamer::mu_).
struct GuestWin {
    uint32_t wid = 0;
    uint32_t pid = 0;
    int layer = 0;
    int x = 0, y = 0, w = 0, h = 0;     // runtime screen points
    std::string owner, bundle;
    uint64_t last_hash = 0;
    int64_t changed_ms = 0;   // last geometry change in the runtime
    int z = 0;                // stacking order in the runtime (higher = in front)
    // macOS minimize ("yellow") and zoom ("green") button centres, client px: the instance's
    // profile values (geometry_, A2-5) until the window's frames show the buttons.
    int min_x = 49, min_y = 26;
    int zoom_x = 72, zoom_y = 26;
    bool buttons_seen = false;   // its frames showed them; until then hit_title takes both profile layouts
    bool created = false;
    uint64_t host_parent = 0;    // the parent its host popup was last made under (sync_host_window)
    int missing = 0;             // consecutive window lists without it (activation blips)
    bool menubar_child = false;   // a menu opened from the menu bar popup: placed under it
    bool toolbar_popup = false;   // a list or popover hanging from a window's toolbar (shown as a menu)
    int covered_rects = -1;   // diagnostics: rects masked in its last rendered frame
};

// P3 W4: what a left press at (x, y) (guest points from the window's top left) hits in the title
// bar. Buttons within 9 points of their centres (min_*, zoom_*: seen in the frames, else the
// profile's; red one spacing left of yellow); Caption: the title band (y < 52, right of the buttons)
// where the frame is plain there.
enum class TitleHit { None, Caption, Close, Minimize, Zoom };
inline TitleHit title_hit(int x, int y, const WindowGeometry& g, int min_x, int min_y, int zoom_x, int zoom_y, bool caption_plain) {
    auto near = [&](int cx, int cy) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 81; };
    const auto red = close_button(g, min_x, min_y);
    if (near(red.first, red.second)) return TitleHit::Close;
    if (near(min_x, min_y)) return TitleHit::Minimize;
    if (near(zoom_x, zoom_y)) return TitleHit::Zoom;
    if (caption_plain && y >= 0 && y < 52 && x >= g.close_w - 10) return TitleHit::Caption;
    return TitleHit::None;
}

// The parent toplevel for a non-app-layer window: the focused app window of the same pid, else the
// frontmost app window of that pid, else 0 (not shown). Only windows already on the desktop count.
inline uint32_t popup_parent(uint32_t pid, uint32_t focused_wid, const std::map<uint32_t, GuestWin>& wins) {
    auto ok = [&](const GuestWin& w) { return w.pid == pid && app_layer(w.layer) && !w.toolbar_popup && w.created; };
    if (auto f = wins.find(focused_wid); f != wins.end() && ok(f->second)) return focused_wid;
    const GuestWin* best = nullptr;
    for (const auto& [wid, w] : wins) if (ok(w) && (!best || w.z > best->z)) best = &w;
    return best ? best->wid : 0;
}

// The Display setting (/api/settings/ui-scale): 0 = Auto (1.0, GNOME scales its outputs itself),
// else 1.0 to 2.5 in 0.25 steps; anything else nullopt.
inline std::optional<float> ui_scale_setting(double v) {
    if (v == 0) return 1.0f;
    const double q = v * 4;
    if (v < 1.0 || v > 2.5 || q != static_cast<double>(static_cast<int>(q))) return std::nullopt;
    return static_cast<float>(v);
}

// The menu bar's hover rule (L-334): shown once the pointer has rested 300 ms in the focused
// window's top 8 points; hidden 1 s after it left both that strip and the bar (and its menus).
struct MenuBarHover {
    int64_t strip_since = 0, last_over = 0;
    bool update(bool in_strip, bool over_bar, bool shown, int64_t now) {   // true: show it
        if (!in_strip) strip_since = 0;
        else if (!strip_since) strip_since = now;
        const bool over = over_bar || (in_strip && (shown || now - strip_since >= 300));
        if (over) last_over = now;
        return over || (shown && now - last_over < 1000);
    }
};

class WindowStreamer {
public:
    // ssh: the current guest connection (nullopt: none). The watch session follows link's edges.
    WindowStreamer(desktop::WindowSink& sink, std::string wsm_root, std::function<std::optional<GuestSsh>()> ssh, GuestLink& link);
    ~WindowStreamer();
    WindowStreamer(const WindowStreamer&) = delete;
    WindowStreamer& operator=(const WindowStreamer&) = delete;

    void start();  // no-op once stop() ran (final review M1: a late host connection during quit)
    void stop();   // joins every thread it started, helpers included; no guest command or start() after it

    // One reporter line, as the watch session reads it (public for tests). Returns its kind.
    WatchEvent::Kind handle_watch_line(std::string_view line);
    // Tests: every ssh and scp the streamer starts goes through f instead of detail::spawn_ssh.
    // Before start() only: the threads read spawn_ without a lock.
    void set_spawn_for_tests(GuestSpawn f) { assert(!running_.load()); spawn_ = std::move(f); }
    // Tests: each placement request_place would start (wid, x, y, w, h in guest points) goes to f instead.
    void set_place_for_tests(std::function<void(uint32_t, int, int, int, int)> f) { assert(!running_.load()); place_hook_ = std::move(f); }
    // Tests: live helper threads (the finished ones are joined first).
    size_t helper_count();
    // The guest's system icons tar to local, refused while it streams past max_bytes (P1 guest_copy_from).
    static constexpr uint64_t kIconTarMax = 256ull << 20;   // ~100 icons of 256x256 are a few MB
    bool copy_icon_tar(const std::filesystem::path& local, uint64_t max_bytes = kIconTarMax);

    // Returns true when the event belonged to a streamed window (and was forwarded).
    bool on_mouse_move(const proto::InputMouseMoveEvent& ev);
    bool on_mouse_button(const proto::InputMouseButtonEvent& ev);
    bool on_scroll(const proto::InputScrollEvent& ev);
    // info (N2a): what the key makes on the host layout; with [experimental] textInput on, a key
    // the US layout cannot type goes to the guest as text (text_route.hpp). Default: a positional key.
    bool on_key(const proto::InputKeyEvent& ev, const desktop::KeyInfo& info = {});
    // KB-1: the [keyboard] mapping for the keys from now on (Settings applies it at once).
    // Also turns the sink's shortcuts inhibitor on or off (keyboard.captureSystemKeys).
    void set_keyboard(const KeyboardMap& map);
    // Natural (true) or traditional (false, the default) vertical wheel direction from now on: [input] scrollDirection
    // (WSMac B-6), given at each desktop connect and when Settings saves it.
    void set_natural_scroll(bool natural) { natural_scroll_.store(natural); }
    // [experimental] horizontalScroll (P6 N1b; off by default): horizontal steps as Shift + vertical wheel.
    void set_horizontal_scroll(bool on) { horizontal_scroll_.store(on); }
    // [experimental] fractionalScale (P6 G2; off by default): the host binds wp_fractional_scale_v1 (read at connect).
    void set_fractional_scale(bool on) { fractional_scale_.store(on); }
    // [experimental] dirtyWindowsOnly (P5 F2; off by default): capture_loop crops only the windows QEMU changed.
    void set_dirty_windows_only(bool on) { dirty_windows_only_.store(on); }
    // [experimental] textInput (P6 N2a; off by default). Text goes to the text sink (send_text by default);
    // with the sink set to nullptr every key stays a positional key, as with the flag off.
    void set_text_input(bool on) { text_input_.store(on); }
    // Tests: where text goes (id, UTF-8) instead of send_text. Set before bind_input.
    void set_text_out(std::function<void(uint64_t, std::string)> f) { text_out_ = std::move(f); }
    // P6 N2b: valid UTF-8 up to kTextMax bytes reaches the focused Mac app through the guest pasteboard and
    // Command+V (text_channel.hpp; no TCC grant). Never blocks: a helper thread pastes, and the input queued
    // meanwhile waits for it. Anything else is dropped; it is never typed as positional keys.
    void send_text(uint64_t id, std::string utf8);
    // The host's events (pointer, button, scroll, key, focus, configure, close) call the on_* members
    // below; W7 hands the filled HostEvents to WaylandHost::connect. Called on the Wayland thread:
    // nothing here waits on the guest (input is queued, guest commands run on helpers).
    void bind_input(desktop::HostEvents& ev);
    void debug_key(const std::string& qcode);   // diagnostics: a key press through the real input path
    bool on_window_action(const proto::WindowActionEvent& ev);
    // The desktop sized the window (w_px, h_px: surface-local logical px, 0 = ours to choose).
    // Maximized, Fullscreen or a tiled size place the Mac window at that size in guest points
    // (px / ui_scale); back to Normal restores the frame from before.
    void on_configure(uint64_t window_id, int w_px, int h_px, desktop::WinState state);
    // The Display setting changed: every window is upserted again at the sink's new ui_scale.
    void rescale();
    // Why an opened app shows no window (#155): "<reason> <detail>" from wsm-app-check.sh, or empty.
    std::string check_app(const std::string& bundle_path);
    // What a press at (x, y) (window points) hits in the window's title bar (title_hit, with the
    // frame's pixels for Caption and both profile layouts while its buttons were never seen).
    TitleHit hit_title(uint64_t window_id, int x, int y);

    // Opens an app inside the runtime by bundle identifier (falls back to a path/name).
    // activation_token (L4, xdg_activation): the app's first window is activated with it.
    bool launch_app(const std::string& bundle_id_or_path, std::string& err, const std::string& activation_token = {});
    // Runs a shell command inside the runtime as the runtime user. Returns exit code.
    int guest_exec(const std::string& command, std::string* out = nullptr, uint32_t timeout_ms = 60000,
                   const std::function<void(const std::string&)>& on_line = {}) const;
    // Runs a short command over the persistent shell session (fast path). Returns exit code.
    int quick(const std::string& command, std::string* out = nullptr, uint32_t timeout_ms = 15000,
              bool counts_as_activity = true);
    // Copies a file into the runtime user's home (remote path relative to $HOME). Copies out of the
    // guest go through guest_copy_from, which caps the size (the uncapped scp copy_from_guest is gone, W7).
    bool copy_to_guest(const std::string& local, const std::string& remote_rel) const;
    // Shared clipboard (text, W5). A guest C line goes to sink.set_clipboard_text; set_guest_clipboard
    // (the host selection, from HostEvents::host_selection) pastes into the Mac. Off: both stop at once.
    // quinced (W7): clipboard_changed and the saved clipboard-off at start call this; bind_input's
    // clipboard_on lets the host skip reading the selection while off.
    void set_clipboard_enabled(bool on) { clip_on_.store(on); }
    void set_guest_clipboard(const std::string& text);
    // The host shares in macOS at ~/Linux/<name> and /Volumes/<name> (WebDavServer's URL);
    // mounted each time the runtime comes up, unmounted when switched off. Safe to call any time.
    void set_share(const std::string& url, bool on);
    // The shares now served, to map a host path to its path in macOS (share_guest_path).
    void set_share_list(std::function<std::vector<Share>()> shares) {
        std::lock_guard<std::mutex> lk(share_mu_);
        share_list_ = std::move(shares);
    }
    void mount_share();
    // Reconnects the window watcher now (after the runtime resumes).
    void kick();

    bool watching() const noexcept { return watching_.load(); }
    bool desktop_ready() const noexcept { return watching_ && setup_detection_known_ && !setup_active_; }
    bool launching() const { std::lock_guard<std::mutex> lock(mu_); return !pending_launches_.empty(); }
    bool setup_active() const noexcept { return setup_active_.load(); }
    bool setup_needs_attention() const noexcept { return setup_needs_attention_.load(); }
    // Monotonic ms (steady_clock) of the last command, copy or input sent to the runtime.
    int64_t last_activity_ms() const noexcept { return last_activity_ms_.load(); }
    size_t window_count() const;
    std::string debug_json() const;   // runtime windows as the streamer sees them (diagnostics, nlohmann)
    std::vector<GuestWin> windows() const;   // the same list (GET /api/windows)
    // Quits macOS did not confirm (L-117); the apps keep running. force_quit kills one of them
    // on the user's explicit request; other pids are refused.
    std::vector<QuitLedger::Entry> unconfirmed_quits();
    bool force_quit(uint32_t pid, std::string& err);
    bool debug_dump_frame(uint32_t wid, const std::string& path);  // last presented frame, .bmp
    uint64_t frames_presented() const noexcept { return frames_.load(); }

    static constexpr uint64_t kIdBase = 1ull << 40;
    bool vnc_live() const noexcept { return vnc_live_.load(); }

private:
    void watch_loop();
    void setup_assistant_loop();
    void capture_loop();
    void menubar_loop();
    // Screendumps on their own thread while the user interacts: the next frame is captured
    // while the current one is cropped and presented (was strictly one after the other:
    // ~36 ms a round, ~28 fps). The capture loop takes the newest finished frame.
    void dump_loop();
    std::mutex dump_mu_;
    std::condition_variable dump_cv_;
    std::vector<uint8_t> dump_px_;                 // RGB, newest finished screendump
    int dump_w_ = 0, dump_h_ = 0;
    uint64_t dump_seq_ = 0;
    uint64_t dump_taken_ = 0;                      // last frame the capture loop took (one ahead at most)
    std::atomic<int64_t> dump_wanted_ms_{0};       // capture loop wants screendumps (last asked)
    // The app's menu bar (File, Edit, View ... without the Apple menu), shown above the focused
    // app window while the pointer is over the strip just above it. It is a window like the
    // others, cut from the runtime's own menu bar, so clicks open the real macOS menus.
    static constexpr uint32_t kMenuBarWid = 0xFFFFFF01u;
    // The layer a toolbar popup takes (GuestWin::toolbar_popup): macOS's pop-up menu layer, so every
    // !app_layer() path treats it as one.
    static constexpr int kPopupLayer = 101;
    std::atomic<uint64_t> focused_host_id_{0};   // the app window GNOME has given keyboard focus
    int menubar_x0_ = 0, menubar_x1_ = 0, menubar_h_ = 0;   // app menus in the runtime, points (mu_)
    uint32_t menubar_parent_ = 0;                  // the app window the bar hangs above (mu_)
    MenuBarHover menubar_hover_;                   // (menubar_loop only)
    std::atomic<uint64_t> ptr_win_{0};             // the window under the pointer, 0 = none of ours
    uint32_t front_wid_ = 0;                       // the guest's frontmost app window in the last list (mu_)
    std::map<std::string, std::pair<std::string, int64_t>> launch_tokens_;   // bundle -> launch token, asked at (mu_)
    std::atomic<int64_t> host_focus_ms_{0};        // last focus-in from the desktop
    uint32_t menubar_pid_ = 0;                     // app whose bar is shown, 0 = hidden (mu_)
    std::atomic<int64_t> menubar_click_ms_{0};
    // Windows partly below the runtime's screen have no pixels there (Xcode came back at y 580,
    // 900 tall, on a 984-point screen: cut off). Each is moved up inside the runtime once, by
    // dragging its title bar there; its Windows window stays where it is.
    std::set<uint32_t> fitted_;   // (mu_)
    // Windows whose host surface is new (a new host connection, a popup made again under another parent):
    // capture_loop presents them whole even if their pixels did not change (mu_).
    std::set<uint32_t> repaint_;
    void fit_offscreen_windows();
    // Setup Assistant (MiniBuddy after an update) showing a screen WSM doesn't click through by
    // itself: its window and the app windows are shown instead of hidden, so the user can answer.
    std::atomic<bool> setup_unhandled_{false};
    void vnc_loop();
    void input_loop();
    void apply_window_list(const std::vector<GuestWinInfo>& list, bool disconnected);
    void sync_host_window(GuestWin& g);
    bool lookup(uint64_t host_id, GuestWin& out) const;
    bool focus_guest_window(const GuestWin& window, bool pointer_click = false, int x = 0, int y = 0);
    void queue_events(const std::string& events_json, bool urgent = true);
public:
    // Files dropped onto a Mac app's window open in that app. Files in a share are opened in
    // place, so saving writes the host file; anything else is copied to ~/Downloads/WSM first.
    // paths: host paths (UTF-8). Each is realpath'ed; a protected path (J14), a ".." component, a
    // folder or special file outside the shares is refused (log "drop: refused <reason>", no path).
    void open_dropped_files(uint64_t host_window_id, const std::vector<std::string>& paths);
    // The same checks and copies, opened in the app with this bundle id (POST /api/apps/launch files, W7).
    void open_files(const std::string& bundle, const std::vector<std::string>& paths);
    // Finder at the host shares (Settings > Files).
    void reveal_windows_drives();
private:
    void queue_abs(int gx, int gy, bool urgent = true);
public:
    // Keyboard focus left WSM's windows: release everything still held in the runtime.
    void on_focus_lost();
private:
    int scp(const std::string& from, const std::string& to, uint32_t timeout_ms) const;

    desktop::WindowSink& sink_;
    std::function<std::optional<GuestSsh>()> ssh_;
    GuestLink& link_;
    uint64_t link_token_ = 0;   // GuestLink subscription while started
    GuestSpawn spawn_;          // detail::spawn_ssh unless a test replaced it
    std::string root_;
    std::string ppm_path_;
    WindowGeometry geometry_;   // the running instance's macOS (L-313); guarded by mu_

    std::atomic<bool> running_{false};
    std::mutex life_mu_;     // start() and stop() never overlap (a start() mid-stop() would assign joinable threads)
    bool stopped_ = false;   // (life_mu_) stop() ran
    std::atomic<bool> watching_{false};
    std::atomic<bool> setup_active_{false};
    std::atomic<bool> setup_detection_known_{false};
    std::atomic<bool> setup_needs_attention_{false};
    std::atomic<uint64_t> frames_{0};
    std::atomic<int64_t> last_input_ms_{0};
    // Last click, key or scroll: pointer moves shortly after one (menus, popovers, hover
    // highlights) get fast frames too, instead of QEMU's slowed-down idle VNC refresh.
    std::atomic<int64_t> last_press_ms_{0};
    // Diagnostics (ms): last screendump's duration, and input -> first presented change.
    std::atomic<int64_t> diag_dump_ms_{0}, diag_lat_ms_{0}, diag_cycle_ms_{0};
    std::atomic<bool> diag_wait_{false};
    std::atomic<uint64_t> diag_lat_samples_{0};   // P5 H1: input_to_frame_ms values stored so far
public:
    std::string latency_json() const {
        return "{\"dump_ms\":" + std::to_string(diag_dump_ms_.load()) + ",\"input_to_frame_ms\":" + std::to_string(diag_lat_ms_.load()) + ",\"cycle_ms\":" + std::to_string(diag_cycle_ms_.load()) +
               ",\"input_samples\":" + std::to_string(diag_lat_samples_.load()) + "}";
    }
private:
    mutable std::atomic<int64_t> last_activity_ms_{0};

    mutable std::mutex mu_;
    std::map<uint32_t, GuestWin> wins_;
    std::map<std::string, int64_t> pending_launches_;
    std::map<uint32_t, std::pair<int, int>> pid_offset_;  // host = runtime + offset
    uint64_t resize_window_ = 0;                          // edge drag in progress (mu_)
    int64_t resize_end_ms_ = 0;                           // last edge drag ended (mu_)
    // Windows sized the window itself (Snap, Maximize, the window menu; #154) or it went into
    // WSM's fullscreen (#150): the Mac window is dragged to the same size inside macOS, one
    // placement at a time, so the picture is the app's own and not a stretched or blank one.
    struct Place {
        uint32_t wid = 0;
        int x = 0, y = 0, w = 0, h = 0;      // target in runtime points
    };
    std::map<uint32_t, Place> place_req_;   // newest request per window (mu_)
    bool place_busy_ = false;              // (mu_)
    Place fit_place(const GuestWin& g, int w, int h) const;
    void request_place(const Place& p);
    std::function<void(uint32_t, int, int, int, int)> place_hook_;   // tests only
    void drag_place(const Place& p);
    struct SavedFrame { int x = 0, y = 0, w = 0, h = 0; };   // no host origin: Wayland clients have none
    std::map<uint32_t, SavedFrame> host_fullscreen_;   // windows in WSMac fullscreen: frame before (mu_)
    void set_host_fullscreen(const GuestWin& g, bool on);
    // macOS' own full screen (green button, Control+Command+F) puts the app in a Space of its own:
    // the Dock and macOS' menu bar slide in over it and every other window disappears (#156).
    // It is left again and WSM's fullscreen used instead. Caller holds mu_.
    std::map<uint32_t, std::pair<int64_t, int>> native_fs_;   // pid -> last attempt, attempts (mu_)
    void leave_native_fullscreen();
    std::map<uint32_t, int64_t> pid_empty_since_;         // app lost its last window at
    std::map<uint32_t, std::string> quit_bundle_;         // bundle id of each pid in pid_empty_since_
    std::mutex quit_mu_;
    QuitLedger unconfirmed_quits_;                        // (quit_mu_)
    void request_quit(uint32_t pid, const std::string& bundle);
    // When the user last asked an app to close a window (Windows close button, the red traffic
    // light, Command+W/Q). Only then does losing its last window quit the app: apps such as
    // Xcode close their welcome or progress window before the next one opens, and were killed
    // in that gap.
    std::map<uint32_t, int64_t> user_close_ms_;
    std::atomic<bool> command_down_{false};
    // Keys (qcode -> evdev code) and mouse buttons (bit 0 left, 1 right, 2 middle) the runtime
    // has seen pressed and not released. A release that never arrives (keyboard focus left the
    // window with Super held) left Control held in macOS: left clicks became right
    // clicks and typing turned into Control shortcuts.
    std::mutex held_mu_;
    std::map<std::string, uint32_t> held_keys_;
    std::set<uint32_t> down_codes_;   // (held_mu_) evdev keys down now: Wayland has no global key state
    KeyMapper keys_;   // (held_mu_) [keyboard]: evdev keys to the Mac keys (KB-1)
    TextKeys text_keys_;                         // (held_mu_) N2a: presses that went as text or were swallowed
    std::map<uint32_t, std::string> key_qcode_;   // (held_mu_) N2a: a press sent on the layout's letter; its release uses it too
    std::atomic<int> ptr_x_{0}, ptr_y_{0};   // the last pointer position (window points) for scroll and button events
    uint32_t held_buttons_ = 0;
    void release_held_input(bool all, const std::string& except_key = {}, int except_button = -1);
    std::atomic<bool> kick_watch_{false};
    std::atomic<int64_t> stack_changed_ms_{0};   // last change of which windows are where in the stack
    std::string stack_sig_;                       // (guarded by mu_)
    // Once, after setup: macOS is up and answering, so the installer is no longer needed.
    // Deletes its leftovers inside macOS and the installer images on Windows (~19 GB).
    void post_setup_cleanup();
    // Instant start: recently used apps are read into macOS's memory, and the most recent one
    // is started hidden, so opening it only has to show a window that already exists.
    void prewarm_apps();
    void fetch_system_icons();
    // P5 W3 (L-20): returns when WSMac's own first-run work (job names it in the log) may start:
    // a quiet guest and no user launch waiting, read every 15 s, or after 10 minutes.
    void wait_for_quiet_guest(const char* job);
    // iOS Simulator devices without Liquid Glass blurs and background indexing (wsm-sim-tune.sh).
    void tune_simulators();
    std::atomic<int64_t> sim_tune_ms_{0};
    void remember_recent(const std::string& bundle_id);
    std::mutex recent_mu_;
    std::string hidden_bundle_;        // started hidden by prewarm_apps; its windows stay
    int64_t hidden_until_ms_ = 0;      // off Windows until the user opens it (guarded by mu_)
    mutable std::mutex share_mu_;
    std::string share_url_;
    bool share_on_ = false;
    std::function<std::vector<Share>()> share_list_;
    std::string guest_path_of_host(const std::string& path) const;   // "" outside every share
    std::atomic<bool> clip_on_{true};
    ClipboardEcho clip_echo_;
    // W5 review I1 / final review M3: one paste worker at a time; a newer text replaces one still waiting.
    std::mutex paste_mu_;
    std::string paste_text_;    // (paste_mu_) the next text for the guest, "" when none
    bool paste_busy_ = false;   // (paste_mu_) a worker helper is running
    std::mutex sh_mu_;
    std::atomic<pid_t> sh_pid_{-1};   // persistent ssh + zsh -s (sh_mu_; stop() signals it without the lock)
    int sh_in_ = -1, sh_out_ = -1;    // (sh_mu_)
    void close_shell();               // caller holds sh_mu_
    std::atomic<int64_t> last_raise_ms_{0};
    std::atomic<uint32_t> last_raise_pid_{0};
    std::atomic<uint32_t> suppressed_buttons_{0};
    float wheel_remainder_ = 0; // host UI thread; retain precise touchpad deltas
    std::atomic<bool> natural_scroll_{false};   // set_natural_scroll; read on the Wayland thread
    std::atomic<bool> horizontal_scroll_{false};   // set_horizontal_scroll; read on the Wayland thread
    std::atomic<bool> fractional_scale_{false};    // set_fractional_scale; read when the host connects
    std::atomic<bool> dirty_windows_only_{false};  // set_dirty_windows_only; read by capture_loop each round
    std::atomic<bool> text_input_{false};          // set_text_input; read on the Wayland thread
    std::function<void(uint64_t, std::string)> text_out_;   // set_text_out, before bind_input
    // P6 N2b: texts waiting for the pasteboard helper, each with the guest modifiers held when it came.
    struct TextJob { std::string text; std::vector<std::string> mods; };
    std::mutex text_mu_;
    std::deque<TextJob> text_q_;    // (text_mu_)
    // One long-lived worker thread: the helper ssh dies with the thread that started it (PDEATHSIG).
    std::condition_variable text_cv_;
    std::thread text_thread_;       // started on the first text (text_mu_), joined by stop()
    bool text_stop_ = false;        // (text_mu_) set by stop()
    // The helper process: only text_thread_, or stop() after joining it.
    pid_t th_pid_ = -1;
    int th_in_ = -1, th_out_ = -1;
    bool th_fresh_ = false;         // started, no reply yet: the first reply may take kTextHelperStartMs
    int64_t text_log_ms_ = 0;       // (text_mu_) the last "text: dropped" line (at most one a minute)
    std::atomic<int64_t> text_fail_until_ms_{0};   // review I1: no helper and no hold until then
    int text_pastes_ = 0;           // worker only: pastes and their max latency since the last aggregate line
    int64_t text_max_ms_ = 0, text_stat_ms_ = 0;
    void text_dropped(size_t bytes, const std::string& why);
    void text_worker();
    bool text_cmd(const std::string& line, std::string& why);   // true on "ok"
    void close_text_helper();
    void push_input(std::string events_json);   // to QMP now, past InputHold (the paste keys, released input)
    float wheel_remainder_x_ = 0; // the same for horizontal scrolling (P6 N1)
    int screen_w_ = 1920, screen_h_ = 1080;               // runtime screen, points

    struct Frame { int w = 0, h = 0; std::vector<uint8_t> px; };
    std::mutex frame_mu_;
    // Last presented pixels (BGRA) per window: the capture loop diffs against them, hit_title and
    // debug_dump_frame read them. Only capture_loop writes (under frame_mu_), so it reads unlocked.
    std::map<uint32_t, Frame> last_frames_;

    // VNC framebuffer (BGRX) and the area changed since the capture loop last looked.
    std::atomic<bool> vnc_live_{false};
    // The VNC socket and the watch ssh process are used by their loop and interrupted by stop()
    // or kick() from other threads. handle_mu_ guards both: a loop clears its field under it
    // before closing the handle, so another thread never acts on a closed (or reused) handle.
    std::mutex handle_mu_;
    std::atomic<int> vnc_sock_{-1};    // shut down by stop(); closed only by vnc_loop
    std::mutex fb_mu_;
    // Writes to the VNC socket come from two threads (update requests, input pokes).
    std::mutex vnc_write_mu_;
    std::vector<uint8_t> fb_;
    int fb_w_ = 0, fb_h_ = 0;
    std::vector<PixelRect> dirty_;   // rects changed since the capture loop last looked (P5 F2)
    std::thread vnc_thread_;

    std::mutex cap_mu_;
    std::condition_variable cap_cv_;
    std::atomic<bool> cap_kick_{false};

    std::mutex in_mu_;
    std::condition_variable in_cv_;
    std::deque<std::string> in_q_;
    InputHold hold_;   // (in_mu_) P6 N2b: input that waits for a text paste

    pid_t watch_pid_ = -1;   // the watch ssh process (handle_mu_); signalled by kick() and stop(), reaped only by watch_loop
    std::vector<GuestWinInfo> last_list_;   // the last W line (the thread calling handle_watch_line)

    // Every guest ssh/scp: through spawn_, tracked while it runs so stop() can end it (live_mu_).
    pid_t spawn_tracked(const std::vector<std::string>& argv, int* out, int* in, bool merge) const;
    template <class F> void with_tracked_spawn(F&& f) const;
    void untrack(pid_t pid) const;
    mutable std::mutex live_mu_;
    mutable std::set<pid_t> live_;
    std::atomic<bool> stopping_{false};   // set by stop(): no guest command or helper starts after it
    // Waits up to ms or until stop(); returns running_. link_up_ (stop_mu_): GuestLink's last edge.
    bool idle(int ms);
    std::mutex stop_mu_;
    std::condition_variable stop_cv_;
    bool link_up_ = false;
    // Short-lived work (quits, relaunches, placements, first-connect work) on a thread stop() joins (TD-45).
    // Returns false (f not run) once stop() began. Finished helpers are joined on the next call.
    bool helper(std::function<void()> f);
    struct Helper { std::thread thread; std::shared_ptr<std::atomic<bool>> done; };
    std::mutex helpers_mu_;
    std::vector<Helper> helpers_;
    std::thread watch_thread_, capture_thread_, input_thread_, setup_thread_, menubar_thread_, dump_thread_;
};

} // namespace wsm::runtime
