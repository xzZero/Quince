#include "wsm/child_processes.hpp"
#include "wsm/product.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/resource_change.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/stream_dirty.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/setup_assistant.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/runtime_desktop.hpp"
#include "wsm/window_pixels.hpp"
#include "wsm/input_batches.hpp"
#include "wsm/input_map.hpp"
#include "wsm/window_focus.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/interop.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/version.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
#include <tlhelp32.h>
#include <shlobj.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <climits>
#include <tuple>
#include <cstdlib>
#include <cctype>
#include <set>

namespace wsm::runtime {

namespace {

// logs\window-stream.log, a local-time stamp on each line: without it the lines could not be
// matched to a boot (bug found 2026-12-09).
std::ofstream stream_log(const std::string& root) {
    std::ofstream o(root + "\\logs\\window-stream.log", std::ios::app);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%04u-%02u-%02u %02u:%02u:%02u ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    o << stamp;
    return o;
}

std::string b64_decode(const std::string& in) {
    static int T[256]; static bool init = false;
    if (!init) {
        for (int& v : T) v = -1;
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[static_cast<unsigned char>(a[i])] = i;
        init = true;
    }
    std::string out; int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (T[c] < 0) continue;
        val = (val << 6) + T[c]; bits += 6;
        if (bits >= 0) { out.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

std::string b64_encode(const std::string& in) {
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

const char* const kDisconnected = "\x01";  // apply_window_list: watcher lost the runtime

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Runtime-side window reporter. Prints "S <w> <h>" once, then "W <list>" whenever the set of
// windows or their geometry changes ("K" as a keepalive otherwise). Entries are
// wid|pid|layer|x|y|w|h|owner|bundle, separated by ';'. Runs until the SSH session closes.
const char* kWindowScript = R"JXA(
ObjC.import('CoreGraphics'); ObjC.import('AppKit');
var so = $.NSFileHandle.fileHandleWithStandardOutput;
function out(s) { so.writeData($(s + "\n").dataUsingEncoding($.NSUTF8StringEncoding)); }
// The runtime's desktop is one flat colour. Nothing else is ever shown, and the host turns
// that colour transparent where it shows through a window's rounded corners.
try {
  var dir = "/Users/wsm/Library/Application Support/WSM", png = dir + "/backdrop.png";
  var fm = $.NSFileManager.defaultManager;
  fm.createDirectoryAtPathWithIntermediateDirectoriesAttributesError(dir, true, $(), null);
  if (!fm.fileExistsAtPath(png)) {
    var rep = $.NSBitmapImageRep.alloc.initWithBitmapDataPlanesPixelsWidePixelsHighBitsPerSampleSamplesPerPixelHasAlphaIsPlanarColorSpaceNameBytesPerRowBitsPerPixel(
      null, 8, 8, 8, 3, false, false, "NSDeviceRGBColorSpace", 0, 0);
    var c = $.NSColor.colorWithDeviceRedGreenBlueAlpha(18/255, 20/255, 22/255, 1);
    for (var y = 0; y < 8; y++) for (var x = 0; x < 8; x++) rep.setColorAtXY(c, x, y);
    rep.representationUsingTypeProperties(4 /* PNG */, $()).writeToFileAtomically(png, true);
  }
  var u = $.NSURL.fileURLWithPath(png), ws = $.NSWorkspace.sharedWorkspace, sc = $.NSScreen.mainScreen;
  var cur = ws.desktopImageURLForScreen(sc);
  if (!cur || cur.isNil() || ObjC.unwrap(cur.path) != png) ws.setDesktopImageURLForScreenOptionsError(u, sc, $(), null);
} catch (e) {}
var f = $.NSScreen.mainScreen.frame;
out("S " + Math.round(f.size.width) + " " + Math.round(f.size.height));
var skip = {"Window Server":1,"Dock":1,"SystemUIServer":1,"Control Center":1,"Spotlight":1,
  "Notification Center":1,"NotificationCenter":1,"WindowManager":1,"Wallpaper":1,"loginwindow":1,
  "TextInputMenuAgent":1,"TextInputSwitcher":1,"universalAccessAuthWarn":1,"CursorUIViewService":1,
  "KeyboardSetupAssistant":1,"Installer Progress":1};
var bundles = {};
function bid(pid) {
  if (bundles[pid] !== undefined) return bundles[pid];
  var a = $.NSRunningApplication.runningApplicationWithProcessIdentifier(pid);
  var b = (a && a.bundleIdentifier && !a.bundleIdentifier.isNil()) ? ObjC.unwrap(a.bundleIdentifier) : "";
  if (a && a.executableURL && !a.executableURL.isNil() && ObjC.unwrap(a.executableURL.lastPathComponent) === "talagentd") b = "__WSM_RESTORE_PLACEHOLDER__";
  if (b) bundles[pid] = b; return b;
}
var last = "", n = 0, lastSetup = null;
// The pasteboard's changeCount never changes in this process (no run loop takes its
// notifications: issue #163, Mac copies never reached Windows), so the text itself is compared,
// by its length and hash, a few times a second.
var pb = $.NSPasteboard.generalPasteboard, pbKey = null, pbTick = 0;
function pbText() { var t = pb.stringForType("public.utf8-plain-text"); return (t && !t.isNil()) ? t : null; }
(function () { var t = pbText(); pbKey = t ? t.length + ":" + t.hash : ""; })();
while (true) {
  if (++pbTick % 6 == 0) {
    var t = pbText(), key = t ? t.length + ":" + t.hash : "";
    if (key != pbKey) {                           // the app copied something: send it to Windows
      pbKey = key;
      if (t && t.length > 0 && t.length < 1000000)
        out("C " + ObjC.unwrap(t.dataUsingEncoding($.NSUTF8StringEncoding).base64EncodedStringWithOptions(0)));
    }
  }
  var l = ObjC.deepUnwrap(ObjC.castRefToObject($.CGWindowListCopyWindowInfo(1 | 16, 0))) || [];
  var r = [], setup = false;
  for (var i = l.length - 1; i >= 0; i--) {   // back to front
    var w = l[i], L = w.kCGWindowLayer, o = w.kCGWindowOwnerName || "";
    if (L >= 0 && L < 500 && w.kCGWindowAlpha !== 0 &&
        (o === "Setup Assistant" || o === "SetupAssistantSpringboard")) setup = true;
    // App windows, panels and menus (up to 101); never macOS's own overlays above that (the
    // first-login "Installer Progress" Apple logo is at 993-996 and covers the whole screen).
    if (L < 0 || L >= 500 || L == 20 || L == 24 || L == 25) continue;
    if (skip[o] || w.kCGWindowAlpha === 0) continue;
    var b = w.kCGWindowBounds;
    if (b.Width < 24 || b.Height < 16) continue;
    if (b.Width > 2 * f.size.width || b.Height > 2 * f.size.height) continue;   // backdrops, not windows
    var bundle = bid(w.kCGWindowOwnerPID);
    if (bundle === "__WSM_RESTORE_PLACEHOLDER__") continue; // frozen session previews are not app windows
    r.push([w.kCGWindowNumber, w.kCGWindowOwnerPID, L, Math.round(b.X), Math.round(b.Y),
            Math.round(b.Width), Math.round(b.Height), o.replace(/[|;]/g, " "), bundle].join("|"));
  }
  if (setup !== lastSetup) { out("A " + (setup ? "1" : "0")); lastSetup = setup; }
  var s = r.join(";");
  if (s != last || ++n % 80 == 0) { out("W " + s); last = s; } else out("K");
  delay(0.05);
}
)JXA";

std::string quote_arg(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += "\\\"";
        else o += c;
    }
    return o + "\"";
}

struct Proc {
    HANDLE process = nullptr;
    HANDLE in_w = nullptr;   // our end of child's stdin
    HANDLE out_r = nullptr;  // our end of child's stdout
};

bool spawn(const std::string& cmdline, Proc& p) {
    // Not inheritable: ssh gets only its two pipe ends, through its handle list (review item 9).
    HANDLE in_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&in_r, &p.in_w, nullptr, 0)) return false;
    if (!CreatePipe(&p.out_r, &out_w, nullptr, 0)) { CloseHandle(in_r); CloseHandle(p.in_w); p = {}; return false; }
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = out_w;
    PROCESS_INFORMATION pi{};
    std::string cl = cmdline;
    BOOL ok = wsm::runtime::create_owned_process_inheriting_a(cl.data(), CREATE_NO_WINDOW, nullptr, si, {in_r, out_w}, &pi);
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (!ok) {
        CloseHandle(p.in_w); CloseHandle(p.out_r);
        p = {};
        return false;
    }
    CloseHandle(pi.hThread);
    p.process = pi.hProcess;
    return true;
}

void close_proc(Proc& p) {
    if (p.in_w) CloseHandle(p.in_w);
    if (p.out_r) CloseHandle(p.out_r);
    if (p.process) CloseHandle(p.process);
    p = {};
}

uint64_t fnv1a(const uint8_t* d, size_t n, uint64_t h = 1469598103934665603ull) {
    // Sampled hash: every 7th byte is enough to notice a changed frame and keeps it cheap.
    for (size_t i = 0; i < n; i += 7) { h ^= d[i]; h *= 1099511628211ull; }
    return h;
}

} // namespace

WindowStreamer::WindowStreamer(compositor::RootlessCompositor& compositor, std::string wsm_root)
    : compositor_(compositor), root_(std::move(wsm_root)) {
    // The per-frame screendump goes to %TEMP% (normally the system SSD), never to the drive
    // holding the runtime, so frame captures don't compete with macOS's own disk reads.
    char tmp[MAX_PATH] = {};
    DWORD n = GetTempPathA(MAX_PATH, tmp);
    ppm_path_ = (n > 0 && n < MAX_PATH ? std::string(tmp) : root_ + "\\cache\\tmp\\") + "wsmac_stream_frame.ppm";
}

WindowStreamer::~WindowStreamer() { stop(); }

std::string WindowStreamer::ssh_base() const {
    return ssh_tool_command("ssh") + " -i " + quote_arg(ssh_private_key_path(root_)) +
           " -p " + std::to_string(runtime_ssh_port(root_, active_instance(root_))) + " -o IdentitiesOnly=yes -o BatchMode=yes" + ssh_trust_options(root_) + " -o LogLevel=ERROR"
           " -o ConnectTimeout=10 -o ServerAliveInterval=10 -o ServerAliveCountMax=3 wsm@127.0.0.1 ";
}

int WindowStreamer::guest_exec(const std::string& command, std::string* out, uint32_t timeout_ms,
                               const std::function<void(const std::string&)>& on_line) const {
    last_activity_ms_.store(now_ms());
    struct Touch { std::atomic<int64_t>& t; ~Touch() { t.store(now_ms()); } } touch{last_activity_ms_};
    Proc p;
    if (!spawn(ssh_base() + quote_arg(command), p)) return -1;
    CloseHandle(p.in_w); p.in_w = nullptr;
    // Security review DI1: on_line gets lines cut at kMaxGuestLine; out keeps at most
    // kMaxGuestOutput bytes, and a command that prints more is stopped.
    GuestLines lines(on_line);
    std::string buf;
    bool over = false;
    char tmp[4096];
    DWORD n = 0;
    const auto take = [&] {
        if (on_line) lines.feed(std::string_view(tmp, n));
        if (out && !append_guest_output(buf, std::string_view(tmp, n))) over = true;
    };
    int64_t deadline = now_ms() + timeout_ms;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(p.out_r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            if (ReadFile(p.out_r, tmp, sizeof(tmp), &n, nullptr) && n > 0) take();
            if (over) { TerminateProcess(p.process, 255); break; }
            continue;
        }
        if (WaitForSingleObject(p.process, 30) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(p.out_r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0 &&
                   ReadFile(p.out_r, tmp, sizeof(tmp), &n, nullptr) && n > 0) take();
            if (on_line) lines.finish();
            break;
        }
        if (now_ms() > deadline) { TerminateProcess(p.process, 255); break; }
    }
    DWORD code = 255;
    GetExitCodeProcess(p.process, &code);
    close_proc(p);
    if (out) *out = buf;
    return static_cast<int>(code);
}

int WindowStreamer::scp(const std::string& from, const std::string& to, uint32_t timeout_ms) const {
    std::string cmd = ssh_tool_command("scp") + " -q -i " +
                      quote_arg(ssh_private_key_path(root_)) +
                      " -P " + std::to_string(runtime_ssh_port(root_, active_instance(root_))) + " -o IdentitiesOnly=yes -o BatchMode=yes" + ssh_trust_options(root_) + ""
                      " -o LogLevel=ERROR -o ConnectTimeout=10 " + quote_arg(from) + " " + quote_arg(to);
    Proc p;
    if (!spawn(cmd, p)) return -1;
    CloseHandle(p.in_w); p.in_w = nullptr;
    char tmp[1024]; DWORD n = 0, avail = 0;
    int64_t deadline = now_ms() + timeout_ms;
    while (WaitForSingleObject(p.process, 50) != WAIT_OBJECT_0) {
        while (PeekNamedPipe(p.out_r, nullptr, 0, nullptr, &avail, nullptr) && avail > 0 &&
               ReadFile(p.out_r, tmp, sizeof(tmp), &n, nullptr) && n > 0) {}
        if (now_ms() > deadline) { TerminateProcess(p.process, 255); break; }
    }
    DWORD code = 255;
    GetExitCodeProcess(p.process, &code);
    close_proc(p);
    return static_cast<int>(code);
}

bool WindowStreamer::copy_to_guest(const std::string& local, const std::string& remote_rel) const {
    return scp(local, "wsm@127.0.0.1:" + remote_rel, 120 * 60 * 1000) == 0;   // a 12 GB Xcode archive on a slow disk
}

bool WindowStreamer::copy_from_guest(const std::string& remote, const std::string& local) const {
    return scp("wsm@127.0.0.1:" + remote, local, 120000) == 0;
}

void WindowStreamer::kick() {
    kick_watch_.store(true);
    std::lock_guard<std::mutex> lock(handle_mu_);
    if (void* proc = watch_proc_.load()) TerminateProcess(static_cast<HANDLE>(proc), 0);
}

// One SSH session kept open with a shell on the other end: commands run in milliseconds
// instead of paying for a new SSH connection (~1 s) each time.
int WindowStreamer::quick(const std::string& command, std::string* out, uint32_t timeout_ms, bool counts_as_activity) {
    if (counts_as_activity) last_activity_ms_.store(now_ms());
    std::lock_guard<std::mutex> lk(sh_mu_);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!sh_proc_ || WaitForSingleObject(static_cast<HANDLE>(sh_proc_), 0) == WAIT_OBJECT_0) {
            if (sh_proc_) { CloseHandle(static_cast<HANDLE>(sh_in_)); CloseHandle(static_cast<HANDLE>(sh_out_)); CloseHandle(static_cast<HANDLE>(sh_proc_)); }
            sh_proc_ = sh_in_ = sh_out_ = nullptr;
            Proc p;
            if (!spawn(ssh_base() + quote_arg("exec /bin/zsh -s"), p)) return -1;
            sh_proc_ = p.process; sh_in_ = p.in_w; sh_out_ = p.out_r;
        }
        std::string line = command + " 2>&1; echo \"__WSM_RC__ $?\"\n";
        DWORD wr = 0;
        if (!WriteFile(static_cast<HANDLE>(sh_in_), line.data(), static_cast<DWORD>(line.size()), &wr, nullptr)) {
            TerminateProcess(static_cast<HANDLE>(sh_proc_), 0);
            continue;
        }
        std::string buf;
        char tmp[4096]; DWORD n = 0, avail = 0;
        int64_t deadline = now_ms() + timeout_ms;
        for (;;) {
            size_t m = buf.find("__WSM_RC__ ");
            if (m != std::string::npos && buf.find('\n', m) != std::string::npos) {
                int rc = std::atoi(buf.c_str() + m + 11);
                if (out) *out = buf.substr(0, m);
                if (counts_as_activity) last_activity_ms_.store(now_ms());
                return rc;
            }
            if (PeekNamedPipe(static_cast<HANDLE>(sh_out_), nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                if (ReadFile(static_cast<HANDLE>(sh_out_), tmp, sizeof(tmp), &n, nullptr) && n > 0 &&
                    !append_guest_output(buf, std::string_view(tmp, n))) {   // security review DI1: too much output
                    TerminateProcess(static_cast<HANDLE>(sh_proc_), 0);
                    return -1;
                }
                continue;
            }
            if (WaitForSingleObject(static_cast<HANDLE>(sh_proc_), 5) == WAIT_OBJECT_0) break;  // shell died
            if (now_ms() > deadline) {                                                   // stuck: start over
                TerminateProcess(static_cast<HANDLE>(sh_proc_), 0);
                return -1;
            }
        }
    }
    return -1;
}

void WindowStreamer::set_guest_clipboard(const std::string& text) {
    if (text.empty() || text.size() > 1000000 || !watching_.load()) return;
    {
        std::lock_guard<std::mutex> lk(clip_mu_);
        if (text == last_clip_) return;                            // came from the guest
        last_clip_ = text;
    }
    std::thread([this, text] {
        quick("printf %s '" + b64_encode(text) + "' | base64 -D | LANG=en_US.UTF-8 pbcopy", nullptr, 15000);
    }).detach();
}

bool WindowStreamer::launch_app(const std::string& app, std::string& err) {
    auto cmd = gui_open_command(app);
    int timeout_ms = 30000;
    if (app == "com.apple.dt.Xcode") {
        // Xcode's first launch (also after each update) installs system components and asks for
        // an administrator password in a dialog. The runtime account has passwordless sudo, so
        // do it here first (0.2 s check; ~30 s once), and Xcode opens straight to its window.
        cmd = "xcodebuild -checkFirstLaunchStatus >/dev/null 2>&1 || { sudo -n xcodebuild -license accept; sudo -n xcodebuild -runFirstLaunch; } >/dev/null 2>&1; " + cmd;
        timeout_ms = 300000;
    }
    int64_t asked_ms = 0;   // 0: a window of the app already shows
    {
        // The user asked for it: its windows may show now (also when it was started hidden).
        std::lock_guard<std::mutex> lk(mu_);
        if (hidden_bundle_ == app) hidden_bundle_.clear();
        bool visible = false;
        for (const auto& [wid, window] : wins_)
            if (window.bundle == app || window.owner == app ||
                (app.find('/') != std::string::npos && guest_app_name(app) == window.owner)) visible = true;
        if (!visible) pending_launches_[app] = asked_ms = now_ms();
    }
    std::string out;
    int rc = quick(cmd, &out, timeout_ms);
    if (rc != 0) {
        { std::lock_guard<std::mutex> lock(mu_); pending_launches_.erase(app); }
        err = out.empty() ? ("exit " + std::to_string(rc)) : out; return false;
    }
    last_input_ms_.store(now_ms());
    if (app.find('/') == std::string::npos && app.find('.') != std::string::npos) remember_recent(app);
    if (asked_ms) {
        // P5 W4 (L-20): no window 45 s after the request, open it once more. "open" on an app that
        // still runs only activates it, so a slow app is not started twice. The list watcher drops
        // the pending entry when a window shows; a newer request for the app replaces it.
        std::thread([this, app, asked_ms] {
            while (running_.load() && !should_relaunch(asked_ms, now_ms(), false, 0)) Sleep(1000);
            bool has_window;
            {
                std::lock_guard<std::mutex> lk(mu_);
                const auto it = pending_launches_.find(app);
                has_window = it == pending_launches_.end() || it->second != asked_ms;
            }
            if (!running_.load() || !should_relaunch(asked_ms, now_ms(), has_window, 0)) return;
            stream_log(root_) << "relaunch " << app << ": no window after 45 s\n";
            quick(gui_open_command(app), nullptr, 30000);
        }).detach();
    }
    return true;
}

void WindowStreamer::remember_recent(const std::string& id) {
    std::lock_guard<std::mutex> lk(recent_mu_);
    const std::string path = root_ + "\\runtime\\config\\recent-apps.txt";
    std::vector<std::string> ids{id};
    std::ifstream in(path);
    for (std::string l; std::getline(in, l) && ids.size() < 6;)
        if (!l.empty() && l != id) ids.push_back(l);
    in.close();
    std::ofstream o(path, std::ios::trunc);
    for (auto& x : ids) o << x << "\n";
}

void WindowStreamer::set_share(const std::string& url, bool on) {
    {
        std::lock_guard<std::mutex> lk(share_mu_);
        share_url_ = url;
        share_on_ = on;
    }
    if (watching_.load()) std::thread([this] { mount_share(); }).detach();
}

namespace {
std::string utf8_of(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}



std::wstring known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}
} // namespace

// C:\Users\x\file.txt -> $HOME/Windows/<share>/... when a share covers it (as the WebDAV share
// mounts it); "" otherwise.
std::string WindowStreamer::guest_path_of_windows(const std::wstring& path) const {
    std::function<std::vector<Share>()> list;
    { std::lock_guard<std::mutex> lk(share_mu_); list = share_list_; }
    return list ? share_guest_path(list(), std::filesystem::path(path)) : std::string();
}

void WindowStreamer::reveal_windows_drives() {
    mount_share();
    quick("mkdir -p ~/Windows; open ~/Windows", nullptr, 15000);
}

void WindowStreamer::open_dropped_files(uint64_t host_window_id, const std::vector<std::wstring>& paths) {
    GuestWin g;
    if (!lookup(host_window_id, g) || paths.empty()) return;
    bool share_on;
    { std::lock_guard<std::mutex> lk(share_mu_); share_on = share_on_ && !share_url_.empty(); }
    const std::string bundle = g.bundle;
    std::vector<std::wstring> list = paths;
    std::thread([this, bundle, list, share_on] {
        if (share_on) mount_share();
        std::string args;
        for (const auto& w : list) {
            std::error_code ec;
            const auto plan = plan_drop(share_on ? guest_path_of_windows(w) : std::string(),
                                        utf8_of(std::filesystem::path(w).filename().wstring()), std::filesystem::is_directory(w, ec));
            if (!plan) continue;
            if (!plan->copy_name.empty()) {   // not on a shared drive: copy it into the runtime first
                quick("mkdir -p ~/Downloads/WSM", nullptr, 10000);
                std::string local;
                try { local = std::filesystem::path(w).string(); } catch (...) { continue; }   // not representable in the ANSI code page
                if (!copy_to_guest(local, "Downloads/WSM/" + plan->copy_name)) continue;
            }
            args += " " + dq_home(plan->open_path);
        }
        if (!args.empty()) quick(drop_open_command(bundle, args), nullptr, 20000);
    }).detach();
}

namespace {
// P2 C2: WSMac's guest helpers, the /Volumes/<share> links and the interop token, sent on stdin to
// "sh -s" after each share change. Sharing off (or automount off) removes the share links.
// shortcut: runs on every mount, one ssh call; add a version check if reconnects get slow.
void deploy_guest_setup(const std::string& root, bool share_on) {
    namespace fs = std::filesystem;
    const auto files = wsm::runtime::load_guest_setup_files(fs::path(root) / "src" / "wsm-guest" / "agent");
    const std::string token = wsm::runtime::load_or_create_interop_token(root);
    const auto g = wsm::runtime::guest_ssh_for_root(root);
    if (!files || token.empty() || g.ssh_exe.empty() || g.key.empty()) {
        stream_log(root) << "Guest setup skipped: helpers, interop token or ssh missing\n";
        return;
    }
    const auto cfg = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path());
    std::vector<wsm::runtime::Share> shares;
    if (share_on && cfg.automount_enabled) shares = wsm::runtime::effective_shares(wsm::runtime::load_shares(root));
    try {
        const int rc = wsm::runtime::run_guest_setup(g, wsm::runtime::guest_setup_stdin(
            *files, shares, cfg.interop_append_windows_path, token, wsm::product::kApiPort, wsm::kWsmVersion,
            wsm::runtime::effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, wsm::runtime::read_host_proxy),
            cfg.interop_enabled && cfg.interop_git_credentials));
        // wsmacd's stderr reaches no one: the result goes to the log.
        stream_log(root) << "Guest setup (helpers, share links, interop token) exited with " << rc << "\n";
    } catch (const std::invalid_argument& e) {
        stream_log(root) << "Guest setup not sent: " << e.what() << "\n";
    }
}
} // namespace

void WindowStreamer::request_quit(uint32_t pid, const std::string& bundle) {
    const std::string script = graceful_quit_script(bundle);
    const int rc = script.empty() ? -1 : guest_exec(script, nullptr, 30000);
    if (quit_request_confirmed(rc)) return;
    stream_log(root_)
        << "Quit not confirmed for " << (bundle.empty() ? "?" : bundle) << " (pid " << pid << ", exit " << rc
        << "); the app keeps running\n";
    std::lock_guard<std::mutex> lk(quit_mu_);
    unconfirmed_quits_.add(pid, bundle, now_ms());
}

std::vector<QuitLedger::Entry> WindowStreamer::unconfirmed_quits() {
    std::lock_guard<std::mutex> lk(quit_mu_);
    return unconfirmed_quits_.list(now_ms());
}

bool WindowStreamer::force_quit(uint32_t pid, std::string& err) {
    {
        std::lock_guard<std::mutex> lk(quit_mu_);
        if (!unconfirmed_quits_.take(pid, now_ms())) { err = "That app has no pending quit."; return false; }
    }
    if (guest_exec(force_quit_script(pid), nullptr, 15000) != 0) { err = "The app could not be force quit."; return false; }
    return true;
}

void WindowStreamer::mount_share() {
    std::string url;
    bool on;
    {
        std::lock_guard<std::mutex> lk(share_mu_);
        url = share_url_;
        on = share_on_;
    }
    if (url.empty()) return;
    for (char c : url) if (c == '\'' || c == '"' || c == '\\') return;
    // Alpha T2: [automount] enabled = false must keep ~/Windows unmounted too, not only the links.
    on = on && wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).automount_enabled;
    const auto commands = on ? share_mount_commands(true, url, guest_path_of_windows(known_folder(FOLDERID_Desktop)),
                                                    guest_path_of_windows(known_folder(FOLDERID_Documents)),
                                                    guest_path_of_windows(known_folder(FOLDERID_Downloads)))
                             : share_mount_commands(false, url, {}, {}, {});
    for (const auto& c : commands) quick(c, nullptr, 30000);
    deploy_guest_setup(root_, on);
}

std::vector<std::string> share_mount_commands(bool on, const std::string& url, const std::string& desk,
                                              const std::string& docs, const std::string& down) {
    std::vector<std::string> out;
    // macOS's own WebDAV client; -S: never show a dialog. Read-write because the server speaks
    // WebDAV class 2 (locks).
    if (on) {
        out.push_back("mkdir -p ~/Windows; mount | grep -q \" on $HOME/Windows \" || /sbin/mount_webdav -S -v Windows '" + url +
                      "' ~/Windows");
        // Your Windows Desktop, Documents and Downloads next to the Mac ones: links in the home
        // folder and in Finder's sidebar, and Save dialogs start in Windows Documents once, so
        // a document saved from a Mac app is simply in Documents on Windows.
        // The /Volumes/<share> links belong to wsmac-guest-setup.sh (deploy_guest_setup, after
        // these). Home links come from the host's paths; the volume is never listed (L-116).
        out.push_back("if mount | grep -q \" on $HOME/Windows \"; then " +
                      home_links_script({{"Windows Desktop", desk}, {"Windows Documents", docs}, {"Windows Downloads", down}}) +
                      "; fi; true");
        out.push_back("if [ ! -e ~/Library/Caches/WSM/.finder-sidebar ]; then "
                      "for f in \"$HOME/Windows\" \"$HOME/Windows Desktop\" \"$HOME/Windows Documents\" \"$HOME/Windows Downloads\"; do "
                      "{ [ -L \"$f\" ] || [ -e \"$f\" ]; } && /usr/bin/sfltool add-item com.apple.LSSharedFileList.FavoriteItems \"file://$f/\" >/dev/null 2>&1; done; "
                      "[ -L \"$HOME/Windows Documents\" ] && defaults write -g NSNavLastRootDirectory -string \"$HOME/Windows Documents\"; "
                      "mkdir -p ~/Library/Caches/WSM && touch ~/Library/Caches/WSM/.finder-sidebar; fi; true");
    } else {
        out.push_back("mount | grep -q \" on $HOME/Windows \" && umount ~/Windows; true");
    }
    return out;
}

// Icons for the "System Apps" folder (Finder, Calculator, ...), rendered inside macOS once and
// unpacked to runtime\apps\icons\system\<bundle id>.png. Without them the folder showed
// letters until each app had been opened once (#141).
void WindowStreamer::fetch_system_icons() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::string dir = root_ + "\\runtime\\apps\\icons\\system";
    if (fs::exists(dir + "\\complete", ec)) return;
    if (!copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-system-icons.sh", "Library/Caches/WSM/wsm-system-icons.sh")) return;
    std::string out;
    if (guest_exec("zsh ~/Library/Caches/WSM/wsm-system-icons.sh ~/Library/Caches/WSM/system-icons.tar", &out, 11 * 60 * 1000) != 0) return;
    int done = 0, total = 0;
    const auto at = out.find("ICONS ");
    if (at == std::string::npos || std::sscanf(out.c_str() + at + 6, "%d %d", &done, &total) < 1 || done <= 0) return;
    fs::create_directories(dir, ec);
    const std::string tar = dir + "\\system-icons.tar";
    if (!copy_from_guest("Library/Caches/WSM/system-icons.tar", tar)) return;
    std::wstring cmd = L"\"" + system_tool(L"tar.exe") + L"\" -xf \"" + fs::path(tar).wstring() + L"\" -C \"" + fs::path(dir).wstring() + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 60000);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    fs::remove(tar, ec);
    // A few bundles have no identifier; a slow first run that stopped early is retried next start.
    if (total > 0 && done + 3 >= total) std::ofstream(dir + "\\complete") << done << "\n";
}

std::string WindowStreamer::check_app(const std::string& bundle_path) {
    // Opened, but no window came (#155): ask macOS why. "CHECK <reason> <detail>", or empty.
    if (bundle_path.empty() || bundle_path.find('\'') != std::string::npos) return {};
    if (!copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-app-check.sh", "Library/Caches/WSM/wsm-app-check.sh")) return {};
    std::string out;
    guest_exec("zsh ~/Library/Caches/WSM/wsm-app-check.sh '" + bundle_path + "'", &out, 30000);
    const auto at = out.find("CHECK ");
    if (at == std::string::npos) return {};
    auto end = out.find('\n', at);
    return out.substr(at + 6, end == std::string::npos ? std::string::npos : end - at - 6);
}

void WindowStreamer::tune_simulators() {
    // A Simulator window appeared: make its booted devices lighter (wsm-sim-tune.sh, once per
    // device). The window shows while a device is still booting (a first boot takes minutes):
    // tried again every 30 s while the script reports one booting, for up to 15 minutes.
    const int64_t now = now_ms();
    if (now - sim_tune_ms_.load() < 20000) return;
    sim_tune_ms_.store(now);
    std::thread([this] {
        if (!copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-sim-tune.sh", "Library/Caches/WSM/wsm-sim-tune.sh")) return;
        for (int round = 0; round < 30; ++round) {
            for (int i = 0; i < (round ? 30 : 5) && running_.load(); ++i) Sleep(1000);
            if (!running_.load()) return;
            std::string out;
            guest_exec("zsh ~/Library/Caches/WSM/wsm-sim-tune.sh", &out, 120000);
            if (out.find("BOOTING") == std::string::npos) return;
        }
    }).detach();
}

void WindowStreamer::prewarm_apps() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(recent_mu_);
        std::ifstream in(root_ + "\\runtime\\config\\recent-apps.txt");
        for (std::string l; std::getline(in, l) && ids.size() < 3;) {
            bool ok = !l.empty() && l.size() < 200;
            for (char c : l) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) ok = false;
            if (ok) ids.push_back(l);
        }
    }
    if (ids.empty()) return;
    // Warm only each recent app's main executable binary (never recursively catting thousands of
    // .lproj/resource files, which saturated slow disks and caused -1712 launch timeouts), and
    // never spawn a hidden instance that can race with a user click and mask its window.
    std::string list;
    for (auto& id : ids) list += " " + id;
    std::thread([this, list] {
        for (int i = 0; i < 15 && running_.load(); ++i) Sleep(1000);
        wait_for_quiet_guest("prewarm");
        if (!running_.load() || !watching_.load()) return;
        quick("( ( for id in" + list + "; do "
              "p=$(osascript -l JavaScript -e \"ObjC.import('AppKit'); $.NSWorkspace.sharedWorkspace.URLForApplicationWithBundleIdentifier('$id').path.js\" 2>/dev/null); "
              "[[ -n $p && -d \"$p/Contents/MacOS\" ]] && taskpolicy -b find \"$p/Contents/MacOS\" -maxdepth 1 -type f -size -96M -exec cat {} + >/dev/null 2>&1; "
              "done ) </dev/null &>/dev/null & )", nullptr, 15000);
    }).detach();
}

void WindowStreamer::wait_for_quiet_guest(const char* job) {
    const int64_t start = now_ms();
    while (running_.load()) {
        std::string out;
        // Not activity: the check must not hold off the idle pause. No answer counts as busy.
        const double load = quick("sysctl -n vm.loadavg", &out, 10000, false) == 0 ? parse_loadavg(out).value_or(99.0) : 99.0;
        bool launch_pending;
        { std::lock_guard<std::mutex> lk(mu_); launch_pending = user_launch_pending(pending_launches_, now_ms()); }
        const int64_t waited = now_ms() - start;
        if (first_run_work_may_start(load, launch_pending, waited)) {
            if (waited >= 15000)
                stream_log(root_) << job << ": waited " << waited / 1000 << " s for a quiet guest (load " << load << ")\n";
            return;
        }
        for (int i = 0; i < 15 && running_.load(); ++i) Sleep(1000);
    }
}

void WindowStreamer::start() {
    if (running_.exchange(true)) return;
    std::filesystem::create_directories(root_ + "\\cache\\tmp");
    watch_thread_ = std::thread(&WindowStreamer::watch_loop, this);
    capture_thread_ = std::thread(&WindowStreamer::capture_loop, this);
    menubar_thread_ = std::thread(&WindowStreamer::menubar_loop, this);
    dump_thread_ = std::thread(&WindowStreamer::dump_loop, this);
    vnc_thread_ = std::thread(&WindowStreamer::vnc_loop, this);
    input_thread_ = std::thread(&WindowStreamer::input_loop, this);
    setup_thread_ = std::thread(&WindowStreamer::setup_assistant_loop, this);
}

void WindowStreamer::stop() {
    if (!running_.exchange(false)) return;
    {
        // Interrupt, never close: each loop closes its own handle after clearing the field.
        std::lock_guard<std::mutex> lock(handle_mu_);
        if (void* proc = watch_proc_.load()) TerminateProcess(static_cast<HANDLE>(proc), 0);
        if (const uintptr_t sock = vnc_sock_.load(); sock != static_cast<uintptr_t>(INVALID_SOCKET))
            shutdown(static_cast<SOCKET>(sock), SD_BOTH);
    }
    in_cv_.notify_all();
    if (sh_proc_) TerminateProcess(static_cast<HANDLE>(sh_proc_), 0);
    if (vnc_thread_.joinable()) vnc_thread_.join();
    if (watch_thread_.joinable()) watch_thread_.join();
    if (capture_thread_.joinable()) capture_thread_.join();
    if (menubar_thread_.joinable()) menubar_thread_.join();
    dump_cv_.notify_all();
    if (dump_thread_.joinable()) dump_thread_.join();
    if (input_thread_.joinable()) input_thread_.join();
    if (setup_thread_.joinable()) setup_thread_.join();
}

std::string WindowStreamer::debug_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::ostringstream o;
    o << "[";
    bool first = true;
    for (auto& [wid, g] : wins_) {
        o << (first ? "" : ",") << "{\"wid\":" << wid << ",\"pid\":" << g.pid << ",\"layer\":" << g.layer << ",\"z\":" << g.z
          << ",\"x\":" << g.x << ",\"y\":" << g.y << ",\"w\":" << g.w << ",\"h\":" << g.h << ",\"missing\":" << g.missing << ",\"covered\":" << g.covered_rects
          << ",\"bundle\":\"" << g.bundle << "\",\"identity_sent\":" << (g.created ? "true" : "false")
          << ",\"presented\":" << [&] { std::lock_guard<std::mutex> plk(presented_mu_); const auto p = presented_.find(wid); return p == presented_.end() ? 0ull : static_cast<unsigned long long>(p->second); }() << "}";
        first = false;
    }
    o << "]";
    return o.str();
}

bool WindowStreamer::debug_dump_frame(uint32_t wid, const std::string& path) {
    std::lock_guard<std::mutex> lk(frame_mu_);
    auto it = frames_by_win_.find(wid);
    if (it == frames_by_win_.end() || it->second.px.empty()) return false;
    const Frame& f = it->second;
    BITMAPFILEHEADER bf{}; BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(bi); bi.biWidth = f.w; bi.biHeight = -f.h; bi.biPlanes = 1; bi.biBitCount = 32;
    bf.bfType = 0x4D42; bf.bfOffBits = sizeof(bf) + sizeof(bi);
    bf.bfSize = bf.bfOffBits + static_cast<DWORD>(f.px.size());
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(&bf), sizeof(bf));
    o.write(reinterpret_cast<const char*>(&bi), sizeof(bi));
    o.write(reinterpret_cast<const char*>(f.px.data()), static_cast<std::streamsize>(f.px.size()));
    return static_cast<bool>(o);
}

size_t WindowStreamer::window_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return wins_.size() - wins_.count(kMenuBarWid);   // WSMac's menu bar strip is no app window
}

void WindowStreamer::watch_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-watch");   // P5 H1: per-thread CPU in wsmac-bench
    uint32_t recovered_updater = 0;
    while (running_.load()) {
        // Never connect over SSH, run wsm-trim/prewarm_apps, or mark the guest "watching" while
        // provisioning owns the runtime; doing so competes with UserAccountUpdater on first sign-in
        // and used to trigger wsmd's idle auto-pause right in the middle of 96% setup.
        std::error_code ec;
        if (std::filesystem::exists(active_vm(root_).setup_running(), ec) ||
            !std::filesystem::exists(active_vm(root_).ready_marker(), ec)) {
            Sleep(2000);
            continue;
        }
        setup_detection_known_.store(false);
        {
            const WindowGeometry g = instance_profile(active_vm(root_)).geometry;
            std::lock_guard<std::mutex> lk(mu_);
            geometry_ = g;
        }
        std::string desktop;
        if (guest_exec(desktop_probe_command(), &desktop, 15000) != 0) { Sleep(2000); continue; }
        if (desktop.rfind("UAU ", 0) == 0) {
            std::istringstream probe(desktop.substr(4));
            uint32_t pid = 0; std::string elapsed;
            if (probe >> pid >> elapsed; pid && account_recovery_due(desktop_elapsed_seconds(elapsed)) && recovered_updater != pid) {
                recovered_updater = pid;
                stream_log(root_)
                    << "Recovering stalled runtime UserAccountUpdater pid " << pid << ", age " << elapsed << "\n";
                guest_exec(recover_runtime_account_command(pid), nullptr, 15000);
            }
            Sleep(2000); continue;
        }
        recovered_updater = 0;
        if (desktop.rfind("LOGIN ", 0) == 0) {
            // A set-up runtime at the login window: its session ended (a logout), and macOS logs
            // in automatically only at boot. Restart it, at most once every 10 minutes.
            static int64_t last_login_reboot = 0;
            const long age = desktop_elapsed_seconds(desktop.substr(6));
            // 2 minutes: automatic login happens within seconds of loginwindow starting, but a
            // slow boot (USB drive, load 100+) kept it at the login window for ~50 s once.
            // An emulated runtime (arm64 PCs, TCG) takes several minutes to get there: restarting
            // it at 2 minutes started its boot over (measured: still at loginwindow at 120 s).
            static const long login_limit = wsm::core::runtime_emulated() ? 600 : 120;
            if (age >= login_limit && (last_login_reboot == 0 || now_ms() - last_login_reboot > 600000)) {
                last_login_reboot = now_ms();
                stream_log(root_)
                    << "Runtime at the login window for " << age << " s: restarting it to log in automatically\n";
                guest_exec("sync; sudo -n shutdown -r now", nullptr, 15000);
                Sleep(20000);
            }
            Sleep(2000); continue;
        }
        if (desktop != "READY\n" && desktop != "READY\r\n") { Sleep(2000); continue; }
        Proc p;
        // SSH can answer during boot, before a GUI session exists. AppKit calls
        // can block indefinitely there; wait for this runtime user's console.
        if (!spawn(ssh_base() + quote_arg("test \"$(stat -f %Su /dev/console)\" = wsm && exec osascript -l JavaScript -"), p)) { Sleep(2000); continue; }
        { std::lock_guard<std::mutex> lock(handle_mu_); watch_proc_ = p.process; }
        DWORD wr = 0;
        WriteFile(p.in_w, kWindowScript, static_cast<DWORD>(std::strlen(kWindowScript)), &wr, nullptr);
        CloseHandle(p.in_w); p.in_w = nullptr;

        std::string acc, last_list;
        char buf[8192];
        DWORD n = 0;
        int64_t last_output = now_ms(); bool received_output = false;
        while (running_.load()) {
            DWORD available = 0;
            if (!PeekNamedPipe(p.out_r, nullptr, 0, nullptr, &available, nullptr)) break;
            if (!available) {
                if (WaitForSingleObject(p.process, 10) == WAIT_OBJECT_0) break;
                if (window_watcher_timed_out(now_ms() - last_output, received_output)) {
                    stream_log(root_) << "Window reporter stopped responding; reconnecting without restarting macOS\n";
                    break;
                }
                continue;
            }
            if (!ReadFile(p.out_r, buf, std::min<DWORD>(sizeof(buf), available), &n, nullptr) || !n) break;
            last_output = now_ms();
            acc.append(buf, n);
            size_t pos;
            while ((pos = acc.find('\n')) != std::string::npos) {
                std::string line = acc.substr(0, pos);
                acc.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                // Screen dimensions arrive before AppKit finishes its cold
                // start. Tight heartbeat deadlines apply only to the reporter
                // loop, not the initial framework loading on a hard disk.
                if (line == "K" || line.rfind("W ", 0) == 0) received_output = true;
                if (line.rfind("S ", 0) == 0) {
                    int w = 0, h = 0;
                    if (std::sscanf(line.c_str() + 2, "%d %d", &w, &h) == 2 && w > 0 && h > 0) {
                        std::lock_guard<std::mutex> lk(mu_);
                        screen_w_ = w; screen_h_ = h;
                    }
                    if (!watching_.exchange(true)) {
                        std::thread([this] {
                            // The first SSH response can arrive before Setup Assistant closes.
                            // Avoid prewarming an app or cleaning up while its overlay is active.
                            while (running_.load() && (!setup_detection_known_.load() || setup_active_.load())) Sleep(500);
                            if (!running_.load()) return;
                            // scp doesn't create folders, and cache cleanup inside macOS can remove it.
                            quick("mkdir -p ~/Library/Caches/WSM/icons ~/Library/Caches/WSM/inbox", nullptr, 15000);
                            if (copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-trim.sh", "Library/Caches/WSM/wsm-trim.sh")) {
                                std::string out;
                                int trc = guest_exec("zsh ~/Library/Caches/WSM/wsm-trim.sh", &out, 120000);
                                prewarm_apps();
                                mount_share();
                                // Signed in: a storage move's new location works (its old copy
                                // may now be deleted), and a grown disk's space is taken.
                                mark_move_proven(root_);
                                run_pending_guest_grow(active_vm(root_).vm_dir(), [this](std::string* grow_out) {
                                    if (!copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-grow-disk.sh", "Library/Caches/WSM/wsm-grow-disk.sh"))
                                        return -1;
                                    return guest_exec("sh ~/Library/Caches/WSM/wsm-grow-disk.sh", grow_out, 180000);
                                });
                                // After the first app launch has had the disk to itself, one
                                // after another, each on a quiet guest (P5 W3, L-20): the 17 GB
                                // leftover cleanup (from 25 s), then the system icons (from 60 s).
                                std::thread([this, trc] {
                                    const int64_t t0 = now_ms();
                                    for (int i = 0; i < 25 && running_.load(); ++i) Sleep(1000);
                                    if (trc == 0) {
                                        wait_for_quiet_guest("post-setup cleanup");
                                        if (running_.load() && watching_.load()) post_setup_cleanup();
                                    }
                                    while (running_.load() && now_ms() - t0 < 60000) Sleep(1000);
                                    wait_for_quiet_guest("system icons");
                                    if (running_.load() && watching_.load()) fetch_system_icons();
                                }).detach();
                            }
                        }).detach();
                    }
                } else if (line.rfind("C ", 0) == 0) {
                    std::string text = b64_decode(line.substr(2));
                    {
                        std::lock_guard<std::mutex> lk(clip_mu_);
                        if (text == last_clip_) continue;          // our own paste coming back
                        last_clip_ = text;
                    }
                    if (on_guest_clipboard_) on_guest_clipboard_(text);
                } else if (line == "A 1") {
                    setup_detection_known_.store(true);
                    if (!setup_active_.exchange(true)) apply_window_list(kDisconnected);
                } else if (line == "A 0") {
                    setup_detection_known_.store(true);
                    if (setup_active_.exchange(false) && !last_list.empty()) apply_window_list(last_list);
                } else if (line.rfind("W", 0) == 0) {
                    last_list = line.size() > 2 ? line.substr(2) : std::string();
                    if (!setup_active_ || setup_unhandled_) apply_window_list(last_list);
                } else if (line == "K") {
                    // Unchanged: apply it again so windows missing from it finish closing.
                    if (!setup_active_ || setup_unhandled_) apply_window_list(last_list);
                }
            }
            if (acc.size() > kMaxGuestOutput) acc.clear();   // security review DI1: no newline in 4 MiB, not a reporter line
        }
        watching_.store(false);
        setup_detection_known_.store(false);
        setup_active_.store(false);
        setup_needs_attention_.store(false);
        { std::lock_guard<std::mutex> lock(handle_mu_); watch_proc_ = nullptr; }
        TerminateProcess(p.process, 0);
        close_proc(p);
        // Runtime gone (paused/stopped/booting): drop its windows, retry shortly.
        apply_window_list(kDisconnected);  // disconnected: drop windows, quit nothing
        for (int i = 0; i < 30 && running_.load() && !kick_watch_.exchange(false); ++i) Sleep(100);
    }
}

void WindowStreamer::setup_assistant_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-setup-guard");   // P5 H1: per-thread CPU in wsmac-bench
    SetupAssistantStep previous = SetupAssistantStep::Unknown;
    int matching_frames = 0;
    int64_t unknown_since = 0;
    const std::string ppm = root_ + "\\cache\\tmp\\wsm-setup-guard.ppm";
    wsm::core::QmpUnixClient q(active_vm(root_).qmp_sock().string());
    while (running_.load()) {
        if (!watching_ || !setup_active_) {
            previous = SetupAssistantStep::Unknown; matching_frames = 0; unknown_since = 0;
            setup_needs_attention_.store(false); setup_unhandled_.store(false); Sleep(500); continue;
        }
        if (!unknown_since) unknown_since = now_ms();
        // The runtime finished setup, so this is MiniBuddy (after an update or new system
        // components). Screens WSM recognises are clicked below; anything else is shown to the
        // user after 20 s, with the app windows, instead of hiding them all behind a banner.
        // Never end Setup Assistant: that logs the user out.
        if (now_ms() - unknown_since > 20000 && !setup_unhandled_.exchange(true)) {
            // A Setup Assistant that loginwindow didn't start (no -MiniBuddyYes: macOS reopening
            // it at login after it was left open, or an upsell agent) ends cleanly with SIGTERM;
            // verified to leave the session alone. The loginwindow MiniBuddy is never ended (that
            // logs the user out): its launch flag is cleared so the next login doesn't show it,
            // and its window is shown so it can be answered.
            quick("defaults delete com.apple.loginwindow MiniBuddyLaunch 2>/dev/null; "
                  "P=$(pgrep -f 'Setup Assistant.app/Contents/MacOS/Setup Assistant$'); "
                  "[ -f /var/db/.AppleSetupDone ] && [ -n \"$P\" ] && kill -TERM $P; true", nullptr, 15000);
        }
        std::string error;
        if (!q.capture_screendump_ppm(ppm, error)) { matching_frames = 0; Sleep(1000); continue; }
        std::ifstream f(ppm, std::ios::binary);
        std::string magic; int w = 0, h = 0, max = 0;
        f >> magic >> w >> h >> max; f.get();
        if (magic != "P6" || w < 160 || h < 90 || w > 8192 || h > 8192 || max != 255) { matching_frames = 0; Sleep(1000); continue; }
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 3);
        f.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        if (static_cast<size_t>(f.gcount()) != pixels.size()) { matching_frames = 0; Sleep(1000); continue; }
        // The templates are Tahoe's screens: on another macOS every screen counts as unknown (V2).
        const bool templates = macos_profile(recorded_macos(active_vm(root_)).value_or("tahoe"))->setup_assistant_templates;
        const auto action = templates ? recognize_setup_assistant(pixels.data(), w, h) : SetupAssistantAction{};
        // The initial country screen is a detection marker, never an actionable button.
        // Apple Account is safe to handle: its template click is specifically "Other Sign-In
        // Options". The following AccountMenu template clicks only "Set Up Later". No
        // credential field or Continue button is ever guessed or submitted.
        if (!setup_action_clickable(action.step)) {
            previous = action.step; matching_frames = 0;
            Sleep(1000); continue;
        }
        unknown_since = 0; setup_needs_attention_.store(false); setup_unhandled_.store(false);
        matching_frames = action.step == previous ? matching_frames + 1 : 1;
        previous = action.step;
        if (matching_frames >= 2 && setup_active_.load() && watching_.load()) {
            // Only these exact setup screens are handled. Unknown screens, including legal or
            // account-specific prompts, are left untouched; never guess at a blue button.
            q.send_mouse_click(action.x, action.y);
            previous = SetupAssistantStep::Unknown; matching_frames = 0;
            Sleep(2500);
        } else Sleep(1000);
    }
}

void WindowStreamer::post_setup_cleanup() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::string cfg = active_vm(root_).config_dir().string() + "\\";
    if (!fs::exists(active_vm(root_).ready_marker(), ec) || fs::exists(cfg + "setup-cleaned", ec)) return;
    // Confirmed working: we got here because macOS booted, logged in, answers over SSH and its
    // window watcher runs. Inside macOS: the installer's own 17 GB copy ("Previous Content").
    std::string out;
    if (!copy_to_guest(root_ + "\\src\\wsm-guest\\agent\\wsm-shrink.sh", "Library/Caches/WSM/wsm-shrink.sh") ||
        guest_exec("taskpolicy -b zsh ~/Library/Caches/WSM/wsm-shrink.sh --leftovers-only", &out, 15 * 60 * 1000) != 0)
        return;  // try again next start
    // On Windows: the downloaded installer / recovery images. Only finished ones: a .part is a
    // download in progress (deleting it killed one), and nothing while a download holds the lock.
    uint64_t freed = 0;
    const std::string inst = root_ + "\\runtime\\reims-ctl\\installers";
    {
        HANDLE lk = CreateFileA((inst + "\\.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (lk == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION) return;   // try again next start
        if (lk != INVALID_HANDLE_VALUE) CloseHandle(lk);
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        bool downloading = false;
        PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
        if (snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe))
            do { downloading |= _wcsicmp(pe.szExeFile, L"reims-util.exe") == 0; } while (Process32NextW(snap, &pe));
        if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
        if (downloading) return;                                   // try again next start
    }
    for (auto& e : fs::directory_iterator(inst, ec)) {
        auto ext = e.path().extension().string();
        for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (!e.is_regular_file(ec) || (ext != ".img" && ext != ".dmg" && ext != ".pkg")) continue;
        uint64_t sz = e.file_size(ec);
        if (fs::remove(e.path(), ec)) freed += sz;
    }
    std::ofstream(cfg + "setup-cleaned") << "installer images removed: " << (freed >> 20) << " MB\n" << out;
    // The disk image only gives the freed space back when it's rewritten offline; wsmd does
    // that the next time the runtime is idle.
    std::ofstream(cfg + "compact-pending") << "after setup\n";
}

void WindowStreamer::apply_window_list(const std::string& list) {
    std::map<uint32_t, GuestWin> seen;
    std::stringstream ss(list);
    std::string item;
    while (std::getline(ss, item, ';')) {
        std::vector<std::string> f;
        std::stringstream is(item);
        std::string part;
        while (std::getline(is, part, '|')) f.push_back(part);
        if (f.size() < 8) continue;
        GuestWin g;
        g.wid = static_cast<uint32_t>(std::stoul(f[0]));
        g.pid = static_cast<uint32_t>(std::stoul(f[1]));
        g.layer = std::stoi(f[2]);
        g.x = std::stoi(f[3]); g.y = std::stoi(f[4]);
        g.w = std::stoi(f[5]); g.h = std::stoi(f[6]);
        g.owner = f[7]; g.bundle = f.size() > 8 ? f[8] : "";
        g.z = static_cast<int>(seen.size());   // list is back to front
        {
            // Started hidden by prewarm_apps and not opened yet: not on the Windows desktop.
            std::lock_guard<std::mutex> lk(mu_);
            if (!hidden_bundle_.empty() && g.bundle == hidden_bundle_ && now_ms() < hidden_until_ms_) continue;
            for (auto pending = pending_launches_.begin(); pending != pending_launches_.end();) {
                const auto& app = pending->first;
                const bool matches = app == g.bundle || app == g.owner ||
                    (app.find('/') != std::string::npos && guest_app_name(app) == g.owner);
                pending = matches ? pending_launches_.erase(pending) : std::next(pending);
            }
        }
        seen[g.wid] = g;
    }

    std::vector<uint32_t> gone;
    std::lock_guard<std::mutex> lk(mu_);
    {
        // Stacking (and bounds) signature: while it just changed, the screen may already show
        // the new order while this list doesn't yet (see capture_loop's clean frames).
        std::string sig;
        for (auto& [wid, g] : seen)
            sig += std::to_string(wid) + ":" + std::to_string(g.z) + ":" + std::to_string(g.x) + "," + std::to_string(g.y) + "," +
                   std::to_string(g.w) + "," + std::to_string(g.h) + ";";
        if (sig != stack_sig_ && list != kDisconnected) { stack_sig_ = sig; stack_changed_ms_.store(now_ms()); }
    }
    // Windows behaviour: closing an app's last window quits the app. Only apps that had a
    // window streamed (so a launching app with no window yet is left alone), after a short grace.
    {
        std::map<uint32_t, int> now_count;
        for (auto& [wid, g] : seen) if (app_layer(g.layer)) now_count[g.pid]++;
        int64_t t = now_ms();
        for (auto& [wid, g] : wins_) {
            if (!app_layer(g.layer) || g.owner == "Finder" || g.bundle == "com.apple.finder" ||
                now_count.count(g.pid) || list == kDisconnected) continue;
            // Only when the user closed it: a window an app replaces by itself (Xcode's welcome
            // window, a splash or progress window) must never take the whole app down.
            const auto closed = user_close_ms_.find(g.pid);
            if (closed == user_close_ms_.end() || t - closed->second > 10000) continue;
            if (pid_empty_since_.emplace(g.pid, t).second) quit_bundle_[g.pid] = g.bundle;
        }
        for (auto it = user_close_ms_.begin(); it != user_close_ms_.end();)
            it = t - it->second > 60000 ? user_close_ms_.erase(it) : std::next(it);
        for (auto it = pid_empty_since_.begin(); it != pid_empty_since_.end();) {
            if (now_count.count(it->first)) { quit_bundle_.erase(it->first); it = pid_empty_since_.erase(it); continue; }
            if (t - it->second > 2500) {
                uint32_t pid = it->first;
                // AppleScript quit only, never a kill (TD-25, L-117); its own SSH session, so a
                // pending consent prompt in macOS does not hold up the shared shell.
                std::thread([this, pid, bundle = quit_bundle_[pid]] { request_quit(pid, bundle); }).detach();
                pid_offset_.erase(pid);
                quit_bundle_.erase(pid);
                it = pid_empty_since_.erase(it);
                continue;
            }
            ++it;
        }
    }
    // While macOS switches the active app it can report no windows (or not all) for ~100 ms.
    // Closing on that blip destroyed and re-created every window on each app switch (flicker),
    // so a window is gone only after 3 lists in a row without it (~300 ms), or on disconnect.
    const bool disconnected = list == kDisconnected;
    for (auto& [wid, g] : wins_) {
        if (wid == kMenuBarWid) continue;     // WSMac's own menu bar strip
        if (seen.count(wid)) { g.missing = 0; continue; }
        if (disconnected || ++g.missing >= 3) gone.push_back(wid);
    }
    for (uint32_t wid : gone) {
        compositor_.destroy_window(kIdBase | wid);
        wins_.erase(wid);
    }
    for (auto& [wid, s] : seen) {
        auto it = wins_.find(wid);
        if (it == wins_.end()) {
            GuestWin& n = wins_[wid] = s;
            n.min_x = geometry_.btn1_x; n.zoom_x = geometry_.btn2_x; n.min_y = n.zoom_y = geometry_.btn_y;
            // Menus of the bar's app that hang from the menu bar (moving along the bar opens the
            // next one without a click), their submenus, and anything right after a click on
            // the bar belong under WSM's bar. Placed by the app's window offset instead, the
            // same menu showed a second time beside the real one.
            if (!app_layer(s.layer) && menubar_pid_ == s.pid) {
                bool sibling_open = false;
                for (const auto& [ow, o] : wins_) sibling_open |= o.menubar_child;
                if (s.y <= menubar_h_ + 12 || sibling_open || now_ms() - menubar_click_ms_.load() < 3000)
                    wins_[wid].menubar_child = true;
            }
            // A normal-layer window that opens inside another window of its app, hanging from
            // that window's toolbar, is a list or popover of it (Safari's address bar suggestions,
            // issue #162): shown as a menu. As a window of its own it took a taskbar button,
            // focus and a raising click on its top row, which chose a suggestion: typing in the
            // address bar "stuck" and windows multiplied.
            if (s.layer == 0 && !wins_[wid].menubar_child) {
                for (const auto& [ow, o] : wins_) {
                    if (ow == wid || ow == kMenuBarWid || o.pid != s.pid || o.layer != 0 || o.toolbar_popup) continue;
                    const bool inside = s.x >= o.x - 2 && s.y >= o.y && s.x + s.w <= o.x + o.w + 2 && s.y + s.h <= o.y + o.h + 2;
                    if (inside && s.y - o.y <= 140 && 2ll * s.w * s.h < 1ll * o.w * o.h) {
                        wins_[wid].toolbar_popup = true;
                        wins_[wid].layer = kPopupLayer;
                        break;
                    }
                }
            }
            sync_host_window(wins_[wid]);
            if (s.bundle == "com.apple.iphonesimulator" && app_layer(s.layer)) tune_simulators();
        } else {
            GuestWin& g = it->second;
            bool moved = g.x != s.x || g.y != s.y || g.w != s.w || g.h != s.h;
            g.x = s.x; g.y = s.y; g.w = s.w; g.h = s.h; g.layer = g.toolbar_popup ? kPopupLayer : s.layer; g.z = s.z;
            if (moved) { g.last_hash = 0; g.changed_ms = now_ms(); sync_host_window(g); }
            // An app still launching reports no bundle ID with its first window (macOS has not
            // registered it yet): its taskbar button had no icon and no group of its own for
            // good. Once the ID comes, the window takes them.
            if (g.bundle.empty() && !s.bundle.empty()) {
                g.bundle = s.bundle;
                g.created = false;
                sync_host_window(g);
            }
        }
    }
    if (!disconnected) leave_native_fullscreen();
}

// Caller holds mu_.
void WindowStreamer::sync_host_window(GuestWin& g) {
    if (g.wid == kMenuBarWid || g.menubar_child) {
        proto::WindowDescriptor d{};
        d.window_id = kIdBase | g.wid;
        d.pid = g.pid;
        d.style_flags = (1u << 3) | (1u << 6);   // guest-drawn, menu-like (no focus, topmost)
        d.bounds = {g.x + menubar_off_.first, g.y + menubar_off_.second, g.w, g.h};
        d.visible = 1;
        compositor_.create_or_update_window(d, g.wid == kMenuBarWid ? "Menu bar" : g.owner);
        return;
    }
    auto off = pid_offset_.find(g.pid);
    if (off == pid_offset_.end()) {
        // First window of this app: place it where it is in the runtime, kept inside the
        // primary monitor's work area. Later windows of the app keep the same offset so menus
        // and sheets line up with their parent.
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        // Window geometry is in runtime points; the compositor multiplies it by its UI scale.
        const float k = compositor_.ui_scale();
        wa = {std::lround(wa.left / k), std::lround(wa.top / k), std::lround(wa.right / k), std::lround(wa.bottom / k)};
        int ox = 0, oy = 0;
        if (g.x + g.w > wa.right) ox = wa.right - (g.x + g.w);
        if (g.y + g.h > wa.bottom) oy = wa.bottom - (g.y + g.h);
        if (g.x + ox < wa.left) ox = wa.left - g.x;
        if (g.y + oy < wa.top) oy = wa.top - g.y;
        off = pid_offset_.emplace(g.pid, std::make_pair(ox, oy)).first;
    }
    proto::WindowDescriptor d{};
    d.window_id = kIdBase | g.wid;
    d.pid = g.pid;
    d.style_flags = (1u << 3) | (!app_layer(g.layer) ? (1u << 6) : 0u);
    d.bounds = {g.x + off->second.first, g.y + off->second.second, g.w, g.h};
    d.visible = 1;
    compositor_.create_or_update_window(d, g.owner);
    if (!g.created) {
        g.created = true;
        std::string bundle = g.bundle, owner = g.owner, icon = app_icon_file(root_, g.bundle, ".ico");
        uint64_t id = d.window_id;
        // The HWND is created asynchronously on the compositor thread.
        // Relaunching or pinning the taskbar button opens the app as its Start menu shortcut does.
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::filesystem::path launcher_path = std::filesystem::path(exe).parent_path() / wsm::product::kLauncherExe;
        const std::string launcher = utf8_of(launcher_path.wstring());
        std::string relaunch;
        std::error_code exists_ec;
        if (!bundle.empty() && bundle.find('"') == std::string::npos && std::filesystem::exists(launcher_path, exists_ec))
            relaunch = "\"" + launcher + "\" \"" + bundle + "\"";
        std::thread([this, id, bundle, icon, relaunch, owner] {
            const bool have_icon = std::filesystem::exists(icon);
            for (int i = 0; i < 100; ++i) {   // up to 5 s: a busy compositor makes it late
                Sleep(50);
                if (compositor_.set_window_identity(id, bundle.empty() ? "" : wsm::product::kAumidPrefixUtf8 + bundle,
                                                    have_icon ? icon : "", have_icon ? relaunch : "",
                                                    owner.empty() ? bundle : owner)) break;
            }
        }).detach();
    }
}

bool WindowStreamer::lookup(uint64_t host_id, GuestWin& out) const {
    if ((host_id & kIdBase) == 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = wins_.find(static_cast<uint32_t>(host_id & 0xFFFFFFFFu));
    if (it == wins_.end()) return false;
    out = it->second;
    return true;
}

bool WindowStreamer::focus_guest_window(const GuestWin& g, bool pointer_click, int x, int y) {
    if (!app_layer(g.layer)) return true;
    std::vector<FocusBounds> windows; int sw = 0, sh = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& [wid, w] : wins_) if (wid != kMenuBarWid) windows.push_back({w.x,w.y,w.w,w.h,w.z});
        sw = screen_w_; sh = screen_h_;
    }
    if (pointer_click && !guest_point_covered(x, y, g.z, windows)) return true;
    if (!pointer_click && std::none_of(windows.begin(), windows.end(), [&](const auto& w){return w.z > g.z;})) return true;
    const auto now = now_ms();
    if (last_raise_pid_.load() == g.pid && now - last_raise_ms_.load() < 300) return true;
    if (auto point = visible_title_point({g.x,g.y,g.w,g.h,g.z}, windows, sw, sh)) {
        // This activates the real guest window in HID order before the actual
        // click, rather than waiting behind a potentially slow SSH/open call.
        last_raise_pid_ = g.pid; last_raise_ms_ = now;
        queue_abs(point->first, point->second);
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}");
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}");
        return true;
    }
    // Completely covered: activate first and consume this click, so it cannot
    // operate a different application underneath the independent host window.
    if (!g.bundle.empty() && now - last_raise_ms_.load() >= 300) {
        last_raise_pid_ = 0; last_raise_ms_ = now;
        std::thread([this, bundle = g.bundle] { quick(gui_open_command(bundle), nullptr, 15000); }).detach();
    }
    return false;
}

namespace {

bool sock_read(SOCKET s, void* buf, size_t len) {
    auto* p = static_cast<char*>(buf);
    while (len) {
        int n = recv(s, p, static_cast<int>(len > (1 << 20) ? (1 << 20) : len), 0);
        if (n <= 0) return false;
        p += n; len -= static_cast<size_t>(n);
    }
    return true;
}
bool sock_write(SOCKET s, const void* buf, size_t len) {
    auto* p = static_cast<const char*>(buf);
    while (len) {
        int n = send(s, p, static_cast<int>(len), 0);
        if (n <= 0) return false;
        p += n; len -= static_cast<size_t>(n);
    }
    return true;
}
uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

} // namespace

// Frames from QEMU's VNC server on a unix socket in the per-user socket directory (the runtime
// is started with -vnc unix:, see wsmac_qemu_extra_args). QEMU tracks which parts of the
// screen changed and sends only those, so a blinking caret costs a few hundred bytes instead
// of a 6 MB screen capture. Pixels land straight in fb_ (BGRX).
void WindowStreamer::vnc_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-vnc");   // P5 H1: per-thread CPU in wsmac-bench
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const std::string vnc_path = runtime_socket_dir(root_) + "\\vnc.sock";
    while (running_.load()) {
        if (!watching_.load()) { vnc_live_.store(false); Sleep(500); continue; }
        // The streamer also launches SSH children with handle inheritance enabled. Keep the
        // VNC connection private to wsmd so a child cannot retain it after this loop closes it.
        SOCKET s = WSASocketW(AF_UNIX, SOCK_STREAM, 0, nullptr, 0,
                              WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        SOCKADDR_UN a{}; a.sun_family = AF_UNIX;
        const bool fits = vnc_path.size() < sizeof(a.sun_path);
        if (fits) std::memcpy(a.sun_path, vnc_path.c_str(), vnc_path.size() + 1);
        if (s == INVALID_SOCKET || !fits || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            if (s != INVALID_SOCKET) closesocket(s);
            vnc_live_.store(false);
            for (int i = 0; i < 30 && running_.load(); ++i) Sleep(100);
            continue;
        }
        int rcv = 8 << 20;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcv), sizeof(rcv));
        { std::lock_guard<std::mutex> lock(handle_mu_); vnc_sock_ = static_cast<uintptr_t>(s); }

        bool ok = true;
        uint8_t b[64];
        // Handshake: RFB 3.8, no authentication (the socket is in the user's own profile).
        ok = ok && sock_read(s, b, 12) && std::memcmp(b, "RFB ", 4) == 0 && sock_write(s, "RFB 003.008\n", 12);
        uint8_t ntypes = 0;
        ok = ok && sock_read(s, &ntypes, 1) && ntypes > 0 && sock_read(s, b, ntypes);
        uint8_t none = 1;
        ok = ok && sock_write(s, &none, 1) && sock_read(s, b, 4) && be32(b) == 0;
        uint8_t shared = 1;
        ok = ok && sock_write(s, &shared, 1) && sock_read(s, b, 24);
        int w = ok ? be16(b) : 0, h = ok ? be16(b + 2) : 0;
        uint32_t name_len = ok ? be32(b + 20) : 0;
        std::vector<uint8_t> name(name_len);
        ok = ok && (name_len == 0 || sock_read(s, name.data(), name_len));
        // 32-bit little-endian true colour with red at bit 16: bytes arrive as B,G,R,X.
        const uint8_t setfmt[20] = {0, 0, 0, 0, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0};
        ok = ok && sock_write(s, setfmt, sizeof(setfmt));
        const uint8_t setenc[12] = {2, 0, 0, 2, 0, 0, 0, 0 /*raw*/, 0xFF, 0xFF, 0xFF, 0x21 /*DesktopSize*/};
        ok = ok && sock_write(s, setenc, sizeof(setenc));
        auto request = [&](bool incremental) {
            uint8_t r[10] = {3, static_cast<uint8_t>(incremental ? 1 : 0), 0, 0, 0, 0,
                             static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h)};
            std::lock_guard<std::mutex> lw(vnc_write_mu_);
            return sock_write(s, r, sizeof(r));
        };
        if (ok) {
            std::lock_guard<std::mutex> lk(fb_mu_);
            fb_w_ = w; fb_h_ = h;
            fb_.assign(static_cast<size_t>(w) * h * 4, 0);
        }
        ok = ok && request(false);
        if (ok) vnc_live_.store(true);

        std::vector<uint8_t> row;
        DWORD rto = 3000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rto), sizeof(rto));
        while (ok && running_.load()) {
            uint8_t type = 0;
            if (!watching_.load()) break;
            if (!sock_read(s, &type, 1)) {
                if (WSAGetLastError() == WSAETIMEDOUT && watching_.load()) continue;  // nothing changed
                break;
            }
            if (type == 0) {                                   // FramebufferUpdate
                if (!sock_read(s, b, 3)) break;
                int n = be16(b + 1);
                int dx0 = INT_MAX, dy0 = INT_MAX, dx1 = 0, dy1 = 0;
                for (int i = 0; i < n && ok; ++i) {
                    if (!sock_read(s, b, 12)) { ok = false; break; }
                    int rx = be16(b), ry = be16(b + 2), rw = be16(b + 4), rh = be16(b + 6);
                    int32_t enc = static_cast<int32_t>(be32(b + 8));
                    if (enc == 0) {
                        if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0 || rx + rw > w || ry + rh > h) { ok = false; break; }
                        const size_t stride = static_cast<size_t>(rw) * 4;
                        row.resize(stride * rh);
                        if (!sock_read(s, row.data(), row.size())) { ok = false; break; }
                        // Commit a complete rectangle atomically. Per-row recv/locking
                        // produced thousands of syscalls and mixed old/new rows.
                        {
                            std::lock_guard<std::mutex> lk(fb_mu_);
                            if (rx + rw <= fb_w_ && ry + rh <= fb_h_)
                                for (int y = 0; y < rh; ++y)
                                    std::memcpy(&fb_[(static_cast<size_t>(ry + y) * fb_w_ + rx) * 4], row.data() + y * stride, stride);
                        }
                        dx0 = std::min(dx0, rx); dy0 = std::min(dy0, ry);
                        dx1 = std::max(dx1, rx + rw); dy1 = std::max(dy1, ry + rh);
                    } else if (enc == -223) {                  // DesktopSize: the screen was resized
                        w = rw; h = rh;
                        std::lock_guard<std::mutex> lk(fb_mu_);
                        fb_w_ = w; fb_h_ = h;
                        fb_.assign(static_cast<size_t>(w) * h * 4, 0);
                        dx0 = 0; dy0 = 0; dx1 = w; dy1 = h;
                    } else { ok = false; }                     // never asked for anything else
                }
                if (!ok) break;
                if (dx1 > dx0) {
                    std::lock_guard<std::mutex> lk(fb_mu_);
                    dirty_x0_ = std::min(dirty_x0_, dx0); dirty_y0_ = std::min(dirty_y0_, dy0);
                    dirty_x1_ = std::max(dirty_x1_, dx1); dirty_y1_ = std::max(dirty_y1_, dy1);
                }
                cap_kick_.store(true);
                cap_cv_.notify_one();
                ok = request(true);
            } else if (type == 1) {                            // SetColourMapEntries (unused)
                if (!sock_read(s, b, 5)) break;
                std::vector<uint8_t> skip(static_cast<size_t>(be16(b + 3)) * 6);
                if (!sock_read(s, skip.data(), skip.size())) break;
            } else if (type == 2) {                            // Bell
            } else if (type == 3) {                            // ServerCutText
                if (!sock_read(s, b, 7)) break;
                std::vector<uint8_t> skip(be32(b + 3));
                if (!skip.empty() && !sock_read(s, skip.data(), skip.size())) break;
            } else break;
        }
        vnc_live_.store(false);
        { std::lock_guard<std::mutex> lock(handle_mu_); vnc_sock_ = static_cast<uintptr_t>(INVALID_SOCKET); }
        closesocket(s);
        for (int i = 0; i < 10 && running_.load(); ++i) Sleep(100);
    }
}

void WindowStreamer::capture_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-capture");   // P5 H1: per-thread CPU in wsmac-bench
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::vector<uint8_t> shot, crop;                 // shot: screendump pixels (RGB)
    uint64_t shot_seq = 0;                           // the dump_loop frame in `shot`
    std::map<uint32_t, std::vector<uint8_t>> prev;   // last presented pixels per window
    std::map<uint32_t, std::tuple<int, int, int, int>> prev_geom;
    // Per window: pixels known to be its own (taken only while the stack was settled). Covered
    // parts are filled from here, so another app's pixels can never get stuck in a window.
    std::map<uint32_t, std::vector<uint8_t>> clean;
    std::set<uint32_t> redo;                          // shown while unsettled: render again once settled
    int64_t last_full = 0;
    while (running_.load()) {
        std::vector<GuestWin> list;
        uint64_t resizing = 0;
        std::set<uint32_t> full;   // in Windows fullscreen: square corners
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& [wid, g] : wins_) list.push_back(g);
            resizing = resize_window_;
            for (auto& [wid, saved] : host_fullscreen_) full.insert(wid);
        }
        auto alive = [&](uint32_t wid) { for (auto& g : list) if (g.wid == wid) return true; return false; };
        for (auto it = prev.begin(); it != prev.end();) it = alive(it->first) ? std::next(it) : prev.erase(it);
        for (auto it = prev_geom.begin(); it != prev_geom.end();) it = alive(it->first) ? std::next(it) : prev_geom.erase(it);
        for (auto it = clean.begin(); it != clean.end();) it = alive(it->first) ? std::next(it) : clean.erase(it);
        const bool settled = now_ms() - stack_changed_ms_.load() > 250;
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            for (auto it = frames_by_win_.begin(); it != frames_by_win_.end();)
                it = alive(it->first) ? std::next(it) : frames_by_win_.erase(it);
        }
        if (list.empty()) {
            std::unique_lock<std::mutex> lk(cap_mu_);
            cap_cv_.wait_for(lk, std::chrono::milliseconds(150));
            continue;
        }
        int64_t t0 = now_ms();
        // QEMU's VNC server checks the screen less often while it's quiet (up to seconds), so
        // right after clicks/keys/scrolls frames come from screendumps; plain mouse hover stays
        // on zero-disk VNC so moving the cursor never triggers 6 MB PPM disk churn.
        const bool typing = now_ms() - last_input_ms_.load() < 900 || now_ms() - stack_changed_ms_.load() < 900;
        // (Tried: VNC only, with QEMU's refresh forced back to 30 ms after each input. Measured
        // slower than screendumps here: median 106 vs 68 ms key -> pixel in Safari.)
        // WSM's QEMU now refreshes VNC at 16 ms and backs off to 100 ms at most (ui/vnc.c):
        // measured 54 frames a second, 18 ms apart, during a Safari animation, where screendumps
        // gave ~23 (43 ms each, a 6 MB file per frame). VNC is used throughout, screendumps only
        // without it; WSMAC_STREAM_SCREENDUMPS=1 brings back the screendumps after input.
        static const bool dumps_after_input = [] {
            char v[4]{};
            return GetEnvironmentVariableA("WSMAC_STREAM_SCREENDUMPS", v, sizeof(v)) > 0 && v[0] == '1';
        }();
        const bool vnc = vnc_live_.load() && !(typing && dumps_after_input);
        int bpp = 4;                                  // VNC: B,G,R,X   screendump: R,G,B

        // The frame to crop from: QEMU's VNC framebuffer (only what changed), or a screendump.
        std::unique_lock<std::mutex> fb_lock(fb_mu_, std::defer_lock);
        const uint8_t* src = nullptr;
        int fw = 0, fh = 0;
        int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;     // changed area this round
        if (vnc) {
            fb_lock.lock();
            src = fb_.data(); fw = fb_w_; fh = fb_h_;
            dx0 = dirty_x0_; dy0 = dirty_y0_; dx1 = dirty_x1_; dy1 = dirty_y1_;
            dirty_x0_ = dirty_y0_ = INT_MAX; dirty_x1_ = dirty_y1_ = 0;
            if (fw <= 0 || fh <= 0) { fb_lock.unlock(); Sleep(50); continue; }
            if (now_ms() - last_full > 2000) { dx0 = 0; dy0 = 0; dx1 = fw; dy1 = fh; last_full = now_ms(); }
        } else {
            // The newest screendump from dump_loop (it already captures the next one meanwhile).
            dump_wanted_ms_.store(now_ms());
            dump_cv_.notify_one();
            {
                std::unique_lock<std::mutex> lk(dump_mu_);
                if (!dump_cv_.wait_for(lk, std::chrono::milliseconds(300), [&] { return dump_seq_ != shot_seq || !running_.load(); }))
                    continue;
                if (!running_.load()) break;
                shot.swap(dump_px_);          // dump_loop refills its own buffer next
                fw = dump_w_; fh = dump_h_;
                shot_seq = dump_seq_;
                dump_taken_ = dump_seq_;
            }
            dump_cv_.notify_all();            // dump_loop may capture the next one now
            if (fw <= 0 || fh <= 0 || shot.size() < static_cast<size_t>(fw) * fh * 3) continue;
            src = shot.data();
            bpp = 3;
            dx0 = 0; dy0 = 0; dx1 = fw; dy1 = fh;
        }

        int sw, sh;
        { std::lock_guard<std::mutex> lk(mu_); sw = screen_w_; sh = screen_h_; }
        double sx = static_cast<double>(fw) / sw, sy = static_cast<double>(fh) / sh;
        compositor_.set_frame_density(static_cast<float>(sx));
        if (dy0 < static_cast<int>(48 * sy) && fw > 200 && fh > 100) {
            // The runtime's menu bar: its height (rows the colour of its top row), and the
            // app's menus between the Apple logo and the first long gap (the status icons are
            // far to the right).
            auto pix = [&](int x, int y) { return src + (static_cast<size_t>(y) * fw + x) * bpp; };
            const uint8_t* bg = pix(fw / 2, 1);
            auto same = [&](const uint8_t* q) { return std::abs(q[0] - bg[0]) < 12 && std::abs(q[1] - bg[1]) < 12 && std::abs(q[2] - bg[2]) < 12; };
            int bar_h = 0;
            while (bar_h < std::min(fh, static_cast<int>(48 * sy)) && same(pix(fw / 2, bar_h))) ++bar_h;
            if (bar_h >= static_cast<int>(18 * sy)) {
                std::vector<std::pair<int, int>> runs;
                int start = -1;
                for (int x = 0; x < fw * 3 / 4; ++x) {
                    bool ink = false;
                    for (int y = bar_h / 6; y < bar_h * 5 / 6 && !ink; ++y) {
                        const uint8_t* q = pix(x, y);
                        ink = std::abs(q[0] - bg[0]) > 40 || std::abs(q[1] - bg[1]) > 40 || std::abs(q[2] - bg[2]) > 40;
                    }
                    if (ink && start < 0) start = x;
                    if (!ink && start >= 0) { runs.push_back({start, x - 1}); start = -1; }
                }
                if (runs.size() >= 2 && runs[0].first < static_cast<int>(60 * sx)) {
                    const int x0 = runs[0].second + static_cast<int>(10 * sx);      // after the Apple logo
                    int x1 = runs[1].second;
                    for (size_t i = 2; i < runs.size() && runs[i].first - x1 < static_cast<int>(120 * sx); ++i) x1 = runs[i].second;
                    x1 += static_cast<int>(12 * sx);
                    std::lock_guard<std::mutex> lk(mu_);
                    menubar_x0_ = static_cast<int>(x0 / sx);
                    menubar_x1_ = static_cast<int>(x1 / sx);
                    menubar_h_ = static_cast<int>(bar_h / sy);
                }
            }
        }

        struct Out { uint32_t wid; int pw, ph, y0, y1; bool full; std::vector<uint8_t> px; double radius = 24; };
        std::vector<Out> outs;
        for (const GuestWin& g : list) {
            int px = static_cast<int>(g.x * sx), py = static_cast<int>(g.y * sy);
            int pw = static_cast<int>(g.w * sx), ph = static_cast<int>(g.h * sy);
            if (px < 0) { pw += px; px = 0; }
            if (py < 0) { ph += py; py = 0; }
            if (px + pw > fw) pw = fw - px;
            if (py + ph > fh) ph = fh - py;
            if (pw <= 0 || ph <= 0) continue;
            // While a window is moving inside the runtime, its reported bounds trail the pixels;
            // presenting then would show the wrong area (flicker). Wait until it settles.
            if (now_ms() - g.changed_ms < 60) continue;
            // An app moving or resizing its own window (a player fitting a new video, a window
            // animating open or to a new size) reports its bounds after the pixels have already
            // moved, frame by frame, so each crop in between held a strip of the macOS desktop
            // at one edge. Keep the last whole frame until the bounds have stopped changing.
            // A resize the user drags on Windows stays live: there the pixels follow the edge.
            const bool user_resizing = resizing == (kIdBase | g.wid);
            if (!user_resizing && prev.count(g.wid) && now_ms() - g.changed_ms < 250) continue;
            auto geom = std::make_tuple(px, py, pw, ph);
            bool geom_changed = prev_geom[g.wid] != geom;
            // Nothing changed inside this window: no work at all.
            const bool must_redo = settled && redo.count(g.wid);
            if (!must_redo && !geom_changed && prev.count(g.wid) && !(dx0 < px + pw && px < dx1 && dy0 < py + ph && py < dy1)) continue;
            if (settled) redo.erase(g.wid); else redo.insert(g.wid);
            // Parts covered by other windows inside the runtime (crop-relative pixel rects).
            // Those pixels belong to the other app; they're masked below.
            std::vector<PixelRect> cover;
            for (const GuestWin& w2 : list) {
                if (w2.wid == g.wid || w2.z <= g.z || w2.wid == kMenuBarWid) continue;   // WSMac's bar: not in the runtime
                // The app's own dropdowns, popovers, sheets and menus: nothing foreign to hide
                // (their own Windows window covers that spot), and masking them froze the parent
                // around them, e.g. Safari's address bar above its Favorites dropdown.
                // Except menus opened from WSM's menu bar: on Windows they hang from the bar, so
                // their pixels inside the app's window would show as a second copy of the menu.
                if (w2.pid == g.pid && !w2.menubar_child) continue;
                // Plus its shadow, which macOS draws outside the window's bounds (deeper below).
                const int sh_side = app_layer(w2.layer) ? 28 : 12, sh_below = app_layer(w2.layer) ? 44 : 16;
                int ox0 = static_cast<int>((w2.x - sh_side) * sx) - px, oy0 = static_cast<int>((w2.y - sh_side) * sy) - py;
                int ox1 = static_cast<int>((w2.x + w2.w + sh_side) * sx) - px, oy1 = static_cast<int>((w2.y + w2.h + sh_below) * sy) - py;
                ox0 = std::max(ox0, 0); oy0 = std::max(oy0, 0); ox1 = std::min(ox1, pw); oy1 = std::min(oy1, ph);
                if (ox0 < ox1 && oy0 < oy1) cover.push_back({ox0, oy0, ox1, oy1});
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (auto wi = wins_.find(g.wid); wi != wins_.end()) wi->second.covered_rects = static_cast<int>(cover.size());
            }
            Out o{g.wid, pw, ph, 0, ph - 1, true, {}};
            o.radius = full.count(g.wid) ? 0.0 : (app_layer(g.layer) ? 24.0 : 8.0) * std::min(sx, sy);
            o.px.resize(static_cast<size_t>(pw) * ph * 4);
            const size_t stride = static_cast<size_t>(pw) * 4;
            for (int row = 0; row < ph; ++row) {
                const uint8_t* r = src + (static_cast<size_t>(py + row) * fw + px) * bpp;
                if (bpp == 4) { std::memcpy(&o.px[row * stride], r, stride); continue; }
                uint8_t* d = &o.px[row * stride];
                for (int c = 0; c < pw; ++c, r += 3, d += 4) { d[0] = r[2]; d[1] = r[1]; d[2] = r[0]; d[3] = 255; }
            }
            if (!cover.empty()) {
                // Keep this window's own last pixels there; never seen yet: its own background
                // (most common colour of a row through its uncovered content).
                auto pit = clean.find(g.wid);
                const bool have_prev = pit != clean.end() && pit->second.size() == o.px.size();
                const std::array<uint8_t, 4> fill = have_prev ? std::array<uint8_t, 4>{} : background_fill(o.px.data(), pw, ph, cover);
                for (auto& rc : cover)
                    for (int row = rc.y0; row < rc.y1; ++row) {
                        uint8_t* d = &o.px[(static_cast<size_t>(row) * pw + rc.x0) * 4];
                        const size_t n = static_cast<size_t>(rc.x1 - rc.x0) * 4;
                        if (have_prev) std::memcpy(d, &pit->second[(static_cast<size_t>(row) * pw + rc.x0) * 4], n);
                        else for (size_t i = 0; i < n; i += 4) std::memcpy(d + i, fill.data(), 4);
                    }
            }
            if (settled) clean[g.wid] = o.px;     // the stack is settled: these pixels are its own
            else if (auto ci = clean.find(g.wid); ci != clean.end() && ci->second.size() != o.px.size()) clean.erase(ci);
            prev_geom[g.wid] = geom;
            outs.push_back(std::move(o));
        }
        if (fb_lock.owns_lock()) fb_lock.unlock();  // the VNC thread may write again

        for (Out& o : outs) {
            const size_t stride = static_cast<size_t>(o.pw) * 4;
            if (bpp == 4) for (size_t i = 3; i < o.px.size(); i += 4) o.px[i] = 255;
            round_window_pixels(o.px.data(), o.pw, o.ph, o.radius);
            // Only upload the rows that changed since the last frame of this window.
            auto& last = prev[o.wid];
            o.full = last.size() != o.px.size();
            if (!o.full) {
                while (o.y0 < o.ph && std::memcmp(&last[o.y0 * stride], &o.px[o.y0 * stride], stride) == 0) ++o.y0;
                if (o.y0 == o.ph) continue;  // unchanged
                while (o.y1 > o.y0 && std::memcmp(&last[o.y1 * stride], &o.px[o.y1 * stride], stride) == 0) --o.y1;
            }
            bool ok = o.full ? compositor_.present_bgra_frame(kIdBase | o.wid, o.pw, o.ph, o.pw * 4, o.px.data())
                             : compositor_.present_bgra_frame(kIdBase | o.wid, o.pw, o.ph, o.pw * 4, o.px.data(),
                                                              0, o.y0, o.pw, o.y1 - o.y0 + 1);
            if (!ok) continue;
            frames_.fetch_add(1);
            {
                std::lock_guard<std::mutex> plk(presented_mu_);
                ++presented_[o.wid];
            }
            if (diag_wait_.exchange(false)) { diag_lat_ms_.store(now_ms() - last_input_ms_.load()); diag_lat_samples_.fetch_add(1); }
            // Find the yellow/green title-bar buttons (BGRA) in the top-left corner.
            if (o.full || o.y0 < 56) {
                const ButtonCentres b = find_title_buttons(o.px.data(), o.pw, o.ph, 1.0);
                std::lock_guard<std::mutex> lk2(mu_);
                auto w = wins_.find(o.wid);
                // Another window's buttons (one in front the window list does not show yet) are ignored.
                if (w != wins_.end() && own_title_buttons(geometry_, b.minimize, b.zoom)) {
                    if (b.minimize) std::tie(w->second.min_x, w->second.min_y) = *b.minimize;
                    if (b.zoom) std::tie(w->second.zoom_x, w->second.zoom_y) = *b.zoom;
                    w->second.buttons_seen |= b.minimize || b.zoom;
                }
            }
            {
                std::lock_guard<std::mutex> lk(frame_mu_);
                Frame& fr = frames_by_win_[o.wid];
                fr.w = o.pw; fr.h = o.ph; fr.px = o.px;
            }
            last = std::move(o.px);
        }

        if (vnc) {
            // Event driven: wake when QEMU sends changed pixels or the window list changes.
            std::unique_lock<std::mutex> lk(cap_mu_);
            cap_cv_.wait_for(lk, std::chrono::milliseconds(100), [&] { return cap_kick_.exchange(false); });
        } else {
            // Screendumps: as fast as they come while the user types or clicks; ~6 fps otherwise
            // (only when VNC isn't available).
            int64_t budget = typing ? 0 : 160;   // typing: dump_loop paces it
            int64_t spent = now_ms() - t0;
            if (typing) diag_cycle_ms_.store(spent);
            if (spent < budget) {
                std::unique_lock<std::mutex> lk(cap_mu_);
                cap_cv_.wait_for(lk, std::chrono::milliseconds(budget - spent), [&] { return cap_kick_.exchange(false); });
            }
        }
    }
}

void WindowStreamer::queue_events(const std::string& events_json, bool urgent) {
    const int64_t now = now_ms();
    last_activity_ms_.store(now);
    if (urgent) {
        last_input_ms_.store(now);
        if (events_json.find("\"down\":true") != std::string::npos) last_press_ms_.store(now);
    }
    {
        std::lock_guard<std::mutex> lk(in_mu_);
        in_q_.push_back(events_json);
    }
    in_cv_.notify_one();
}

void WindowStreamer::queue_abs(int gx, int gy, bool urgent) {
    int sw, sh;
    { std::lock_guard<std::mutex> lk(mu_); sw = screen_w_; sh = screen_h_; }
    if (gx < 0) gx = 0;
    if (gy < 0) gy = 0;
    if (gx >= sw) gx = sw - 1;
    if (gy >= sh) gy = sh - 1;
    long ax = static_cast<long>(gx) * 32767 / (sw - 1);
    long ay = static_cast<long>(gy) * 32767 / (sh - 1);
    queue_events("M{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":" + std::to_string(ax) +
                 "}},{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":" + std::to_string(ay) + "}}", urgent);
}

void WindowStreamer::input_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-input");   // P5 H1: per-thread CPU in wsmac-bench
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    // Its own QMP connection, kept open: every key and click paid a connect and handshake.
    const std::string vmd = active_vm(root_).vm_dir().string();
    wsm::core::QmpSession qmp(runtime_socket_dir(root_) + "\\in.sock", vmd + "\\qmp.sock");
    std::set<std::string> held_keys;
    InputCadence cadence;
    HANDLE input_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!input_timer) input_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    while (running_.load()) {
        std::deque<std::string> batch;
        {
            std::unique_lock<std::mutex> lk(in_mu_);
            in_cv_.wait_for(lk, std::chrono::milliseconds(200), [&] { return !in_q_.empty() || !running_.load(); });
            batch.swap(in_q_);
        }
        if (batch.empty()) continue;
        for (const auto& events : synchronized_input_batches(batch)) {
            const auto delay = cadence.wait_ms(events, now_ms());
            if (delay > 0) {
                LARGE_INTEGER due{}; due.QuadPart = -delay * 10000;
                if (input_timer && SetWaitableTimer(input_timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(input_timer, static_cast<DWORD>(delay + 20));
                else Sleep(static_cast<DWORD>(delay));
            }
            std::string resp;
            const auto key = input_key_code(events);
            if (!key.empty() && events.find("\"down\":true") != std::string::npos) held_keys.insert(key);
            // QEMU's main loop can stall for a moment (disk I/O on a slow drive, a busy guest):
            // wait longer for the acknowledgement and try again. The rest of the batch is never
            // dropped: it used to be (break), together with the key releases queued in it, so
            // letters went missing and keys stayed down in macOS ("the keyboard is stuck").
            const std::string cmd = "{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[" + events + "]}}";
            bool delivered = qmp.execute(cmd, resp, 3000);
            for (int retry = 0; !delivered && retry < 2 && running_.load(); ++retry) {
                Sleep(50);
                delivered = qmp.execute(cmd, resp, 3000);
            }
            if (!delivered) {
                stream_log(root_)
                    << "input-send-event not acknowledged after retries: " << resp.substr(0, 200) << "\n";
                continue;   // a key release follows in the queue; nothing is thrown away
            }
            if (!key.empty() && events.find("\"down\":false") != std::string::npos) held_keys.erase(key);
            cadence.delivered(events, now_ms());
            if (events.find("\"down\"") != std::string::npos) {
                // Capture after delivery, not before QEMU receives the click/key.
                diag_wait_.store(true); cap_kick_.store(true); cap_cv_.notify_one();
            }
        }
    }
    if (input_timer) CloseHandle(input_timer);
}

bool WindowStreamer::on_mouse_move(const proto::InputMouseMoveEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return false;
    // Hover alone stays on VNC (no screendump churn), but right after a click, key or scroll
    // the pointer is usually walking through a menu or popover: keep frames fast meanwhile.
    queue_abs(g.x + ev.x, g.y + ev.y, now_ms() - last_press_ms_.load() < 2500);
    return true;
}

bool WindowStreamer::on_mouse_button(const proto::InputMouseButtonEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return false;
    if (ev.button > 2) return true;
    const uint32_t bit = 1u << ev.button;
    if (g.wid == kMenuBarWid && ev.pressed) menubar_click_ms_.store(now_ms());
    release_held_input(false, {}, static_cast<int>(ev.button));
    if (!ev.pressed && (suppressed_buttons_.fetch_and(~bit) & bit)) return true;
    if (ev.pressed && !focus_guest_window(g, true, g.x + ev.x, g.y + ev.y)) {
        suppressed_buttons_.fetch_or(bit); return true;
    }
    if (ev.pressed && ev.button == 0 && app_layer(g.layer)) {
        std::lock_guard<std::mutex> lk(mu_);   // the red close button area of the title bar
        if (in_title_buttons(geometry_, ev.x, ev.y)) user_close_ms_[g.pid] = now_ms();
    }
    queue_abs(g.x + ev.x, g.y + ev.y);
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        if (ev.pressed) held_buttons_ |= bit;
        else held_buttons_ &= ~bit;
    }
    const char* b = ev.button == 1 ? "right" : ev.button == 2 ? "middle" : "left";
    queue_events(std::string("E{\"type\":\"btn\",\"data\":{\"down\":") + (ev.pressed ? "true" : "false") +
                 ",\"button\":\"" + b + "\"}}");
    return true;
}

bool WindowStreamer::on_scroll(const proto::InputScrollEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return false;
    release_held_input(false);
    if (!focus_guest_window(g, true, g.x + ev.x, g.y + ev.y)) return true;
    queue_abs(g.x + ev.x, g.y + ev.y);
    const WheelSteps steps = wheel_steps(wheel_remainder_x_, wheel_remainder_, ev.delta_x, ev.delta_y);
    // One queued item per wheel message and direction; the input thread merges notches into few HID reports.
    const bool natural = natural_scroll_.load();
    for (const auto [n, b] : {std::pair{steps.y, wheel_button(true, steps.y, natural)},
                              std::pair{steps.x, wheel_button(false, steps.x, natural)}}) {
        if (n == 0) continue;
        std::string events = "W";
        for (int i = 0; i < std::abs(n); ++i) {
            if (i) events += ',';
            events += std::string("{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"") + b +
                      "\"}},{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"" + b + "\"}}";
        }
        queue_events(events);
    }
    return true;
}

// Releases in the runtime what it holds but Windows no longer does (all = everything held).
void WindowStreamer::release_held_input(bool all, const std::string& except_key, int except_button) {
    // Keys the capture hook took are down although Windows never saw them (KB-1).
    auto down = [this](int vk) { return compositor_.key_down(static_cast<uint32_t>(vk)); };
    std::vector<std::string> keys;
    std::vector<const char*> buttons;
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        if (all) keys_.reset();
        for (auto it = held_keys_.begin(); it != held_keys_.end();) {
            if (it->first != except_key && (all || !down(static_cast<int>(it->second)))) {
                keys.push_back(it->first);
                it = held_keys_.erase(it);
            } else {
                ++it;
            }
        }
        // GetAsyncKeyState reads the physical buttons; Windows' button swap maps them.
        const bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
        const int vks[3] = {swap ? VK_RBUTTON : VK_LBUTTON, swap ? VK_LBUTTON : VK_RBUTTON, VK_MBUTTON};
        const char* names[3] = {"left", "right", "middle"};
        for (int b = 0; b < 3; ++b) {
            if (!(held_buttons_ & (1u << b)) || b == except_button || (!all && down(vks[b]))) continue;
            held_buttons_ &= ~(1u << b);
            buttons.push_back(names[b]);
        }
    }
    for (const auto& q : keys) {
        if (q == "meta_l" || q == "meta_r") command_down_.store(false);
        queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
    }
    for (const char* b : buttons)
        queue_events(std::string("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"") + b + "\"}}");
}

void WindowStreamer::on_focus_lost() {
    release_held_input(true);
    // A click on the menu bar strip never takes focus; anything else outside the app windows
    // ends the bar for now.
    if (now_ms() - menubar_click_ms_.load() > 1500) focused_host_id_.store(0);
}

void WindowStreamer::set_keyboard(const KeyboardMap& map) {
    std::lock_guard<std::mutex> lk(held_mu_);
    keys_.map = map;
}

bool WindowStreamer::on_key(const proto::InputKeyEvent& ev) {
    if ((ev.window_id & kIdBase) == 0) return false;
    std::string q;
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        q = map_vk_to_qcode(keys_.map, ev.vk_code);
    }
    if (q.empty()) return true;
    // Windows' auto-repeat (another key-down ~30 times a second while held): macOS repeats keys
    // itself. Forwarding them queued a 10 ms keyboard slot each, so the release of a held arrow
    // or Backspace waited behind them and the cursor ran on after the key was let go.
    if (ev.pressed && ev.repeat) {
        std::lock_guard<std::mutex> lk(held_mu_);
        if (held_keys_.count(q)) return true;
    }
    release_held_input(false, q);
    std::vector<QKey> events;   // one key, or a translated shortcut (translateShortcuts)
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        events = keys_.key(ev.vk_code, ev.pressed != 0, [this](uint32_t vk) { return compositor_.key_down(vk); });
        for (const auto& e : events) {
            if (e.down) held_keys_[e.qcode] = e.vk;
            else held_keys_.erase(e.qcode);
        }
    }
    for (const auto& e : events)
        if (e.qcode == "meta_l" || e.qcode == "meta_r") command_down_.store(e.down);
    if (ev.pressed && command_down_.load() && (q == "w" || q == "q")) {
        // Command+W / Command+Q: the frontmost app (top normal window) is being closed.
        std::lock_guard<std::mutex> lk(mu_);
        const GuestWin* top = nullptr;
        for (const auto& [wid, w] : wins_) if (app_layer(w.layer) && (!top || w.z > top->z)) top = &w;
        if (top) user_close_ms_[top->pid] = now_ms();
    }
    for (const auto& e : events)
        queue_events(std::string("E{\"type\":\"key\",\"data\":{\"down\":") + (e.down ? "true" : "false") +
                     ",\"key\":{\"type\":\"qcode\",\"data\":\"" + e.qcode + "\"}}}");
    return true;
}

void WindowStreamer::debug_key(const std::string& q) {
    for (char c : q) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return;
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
}

int WindowStreamer::hit_caption(uint64_t window_id, int x, int y) {
    GuestWin g;
    if (!lookup(window_id, g)) return 0;
    {
        std::lock_guard<std::mutex> lock(frame_mu_);
        if (auto it = frames_by_win_.find(g.wid); it != frames_by_win_.end() && g.w > 0 && g.h > 0 &&
            x >= 0 && y >= 0 && x < g.w && y < g.h && !it->second.px.empty()) {
            const auto& frame = it->second;
            const int px = std::clamp(x * frame.w / g.w, 0, frame.w - 1);
            const int py = std::clamp(y * frame.h / g.h, 0, frame.h - 1);
            if (frame.px[(static_cast<size_t>(py) * frame.w + px) * 4 + 3] < 16) return HTTRANSPARENT;
        }
    }
    if (!app_layer(g.layer)) return 0;
    // macOS's yellow button minimizes the Windows window (in the runtime it would hide the
    // window in the Dock, which nobody can see); green toggles host fullscreen without
    // creating a hidden macOS Space. Red goes to the app and closes its window properly.
    WindowGeometry geo;
    { std::lock_guard<std::mutex> lk(mu_); geo = geometry_; }
    auto close_to = [&](int cx, int cy) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 81; };
    if (!g.buttons_seen) {
        if (const int ht = profile_button_hit(geo, x, y)) return ht;   // grey since it opened: either layout
    } else {
        if (close_to(g.min_x, g.min_y)) return 8;    // HTMINBUTTON
        if (close_to(g.zoom_x, g.zoom_y)) return 9;  // HTMAXBUTTON: host fullscreen
    }
    const int buttons_w = geo.close_w;
    if (y < 0 || y >= 52 || x < buttons_w - 10) return 0;   // title band; traffic lights excluded
    std::lock_guard<std::mutex> lk(frame_mu_);
    auto it = frames_by_win_.find(g.wid);
    if (it == frames_by_win_.end()) return 0;
    const Frame& f = it->second;
    if (x >= f.w - 8 || y >= f.h) return 0;
    // The bar can be grabbed wherever nothing sharp is drawn: plain title bar, Safari's glass
    // toolbar with a gradient behind it, or the title text. A click there that doesn't move the
    // window is handed to the app (compositor), so buttons and fields on the bar still work.
    const uint8_t* c = &f.px[(static_cast<size_t>(y) * f.w + x) * 4];
    auto px_at = [&](int xx, int yy) { return &f.px[(static_cast<size_t>(yy) * f.w + xx) * 4]; };
    auto diff = [](const uint8_t* a, const uint8_t* b) {
        return std::max(std::abs(a[0] - b[0]), std::max(std::abs(a[1] - b[1]), std::abs(a[2] - b[2])));
    };
    // 1. Smooth: no edge between neighbouring pixels (icons, glyphs and outlines have edges).
    if (caption_is_plain(f.px.data(), f.w, f.h, x, y)) return 2;  // HTCAPTION
    // 2. The window's title: grey anti-aliased text on mostly plain bar.
    int plain = 0, total = 0;
    for (int dy = -5; dy <= 5; ++dy) {
        int yy = y + dy;
        if (yy < 0 || yy >= f.h) continue;
        for (int dx = -7; dx <= 7; ++dx) {
            int xx = x + dx;
            if (xx < 0 || xx >= f.w) continue;
            const uint8_t* q = px_at(xx, yy);
            ++total;
            if (diff(q, c) <= 6) { ++plain; continue; }
            bool grey = std::abs(q[0] - q[1]) <= 10 && std::abs(q[1] - q[2]) <= 10;
            if (!grey) return 0;
        }
    }
    if (total == 0 || plain * 2 < total) return 0;   // mostly bar, at most some text
    return 2;  // HTCAPTION
}

void WindowStreamer::dump_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-dump");   // P5 H1: per-thread CPU in wsmac-bench
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    // Its own QMP connection, kept open (a new one per screendump cost a handshake per frame).
    const std::string vmd = active_vm(root_).vm_dir().string();
    wsm::core::QmpSession qmp(runtime_socket_dir(root_) + "\\cap.sock", vmd + "\\qmp.sock");
    std::vector<uint8_t> px;
    while (running_.load()) {
        {
            // Only while the capture loop asked within the last half second.
            std::unique_lock<std::mutex> lk(dump_mu_);
            dump_cv_.wait_for(lk, std::chrono::milliseconds(100), [&] {
                return !running_.load() || (now_ms() - dump_wanted_ms_.load() < 500 && dump_seq_ == dump_taken_);
            });
            if (!running_.load()) break;
            if (now_ms() - dump_wanted_ms_.load() >= 500 || dump_seq_ != dump_taken_) continue;
        }
        std::string err;
        const int64_t td = now_ms();
        if (!qmp.capture_screendump_ppm(ppm_path_, err)) { Sleep(300); continue; }
        diag_dump_ms_.store(now_ms() - td);
        std::ifstream f(ppm_path_, std::ios::binary);
        if (!f) { Sleep(50); continue; }
        std::string magic; int w = 0, h = 0, maxv = 0;
        f >> magic >> w >> h >> maxv;
        f.get();
        if (magic != "P6" || w <= 0 || h <= 0) { Sleep(50); continue; }
        px.resize(static_cast<size_t>(w) * h * 3);
        f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
        if (!f) { Sleep(20); continue; }
        {
            std::lock_guard<std::mutex> lk(dump_mu_);
            dump_px_.swap(px);
            dump_w_ = w; dump_h_ = h;
            ++dump_seq_;
        }
        dump_cv_.notify_all();
    }
}

void WindowStreamer::fit_offscreen_windows() {
    struct Fit { uint32_t wid, pid; int x, y, w, h, z; };
    std::vector<Fit> todo;
    std::vector<FocusBounds> all;
    int sw = 0, sh = 0, top_limit = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // Not while the user is busy in the runtime: the drag uses the same pointer.
        if (now_ms() - last_input_ms_.load() < 1500) return;
        {
            std::lock_guard<std::mutex> hk(held_mu_);
            if (held_buttons_) return;
        }
        sw = screen_w_; sh = screen_h_;
        top_limit = menubar_h_ > 0 ? menubar_h_ : 30;
        std::map<uint32_t, int> per_pid;
        for (const auto& [wid, w] : wins_) if (wid != kMenuBarWid && w.layer == 0) per_pid[w.pid]++;
        for (auto it = fitted_.begin(); it != fitted_.end();) it = wins_.count(*it) ? std::next(it) : fitted_.erase(it);
        for (const auto& [wid, w] : wins_) {
            if (wid == kMenuBarWid) continue;
            all.push_back({w.x, w.y, w.w, w.h, w.z});
            // One app window only: its Windows position is kept through the app's offset.
            if (w.layer != 0 || fitted_.count(wid) || per_pid[w.pid] != 1 || now_ms() - w.changed_ms < 800) continue;
            if (w.h > sh - top_limit || w.w > sw || w.y + w.h <= sh) continue;
            todo.push_back({wid, w.pid, w.x, w.y, w.w, w.h, w.z});
        }
        for (const auto& f : todo) fitted_.insert(f.wid);
    }
    for (const auto& f : todo) {
        const auto point = visible_title_point({f.x, f.y, f.w, f.h, f.z}, all, sw, sh);
        if (!point) continue;
        const int dy = std::max(top_limit, sh - f.h - 8) - f.y;   // up, fully on screen
        if (dy >= 0) continue;
        {
            std::lock_guard<std::mutex> lk(mu_);
            pid_offset_[f.pid].second -= dy;   // the Windows window doesn't move
        }
        queue_abs(point->first, point->second);
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}");
        queue_abs(point->first, point->second + dy / 2);
        queue_abs(point->first, point->second + dy);
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}");
    }
}

void WindowStreamer::menubar_loop() {
    SetThreadDescription(GetCurrentThread(), L"wsmac-menubar");   // P5 H1: per-thread CPU in wsmac-bench
    int64_t hover_until = 0;
    int64_t last_fit = 0;
    int64_t edge_since = 0, edge_last = 0;   // pointer resting against the top edge (no room above the window)
    while (running_.load()) {
        Sleep(40);
        if (now_ms() - last_fit > 1000) { last_fit = now_ms(); fit_offscreen_windows(); }
        const uint64_t fid = focused_host_id_.load();
        const float k = compositor_.ui_scale();
        POINT cur{};
        GetCursorPos(&cur);
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        // Before taking mu_: the compositor's lock is held while it moves windows, and a move
        // calls back into this class (mu_). Asking it under mu_ deadlocked both (wsmd hung).
        int left = 0, top = 0, right = 0, bottom = 0;
        const bool have_rect = fid && compositor_.window_screen_rect(fid, left, top, right, bottom);
        std::lock_guard<std::mutex> lk(mu_);
        const bool shown = menubar_pid_ != 0;
        auto hide = [&]() {
            if (!shown) return;
            compositor_.destroy_window(kIdBase | kMenuBarWid);
            wins_.erase(kMenuBarWid);
            menubar_pid_ = 0;
        };
        auto it = fid ? wins_.find(static_cast<uint32_t>(fid & 0xFFFFFFFFu)) : wins_.end();
        if (it == wins_.end() || !app_layer(it->second.layer) || menubar_h_ <= 0 || menubar_x1_ <= menubar_x0_) { hide(); continue; }
        const GuestWin& g = it->second;
        // The app window as it is on the Windows desktop (wherever the user dragged it).
        if (!have_rect) { hide(); continue; }
        const int bar_h_px = static_cast<int>(std::lround(menubar_h_ * k));
        // Room above the window: the bar sits right above it and shows only while the pointer
        // is in that space, never over the window. No room (window at the top of the screen):
        // pushing the pointer against the top edge shows it, as macOS does in full screen.
        const bool room = top - wa.top >= bar_h_px;
        const int strip_top = room ? top - bar_h_px : wa.top;
        const int strip_bottom = strip_top + bar_h_px;
        const int bar_x = static_cast<int>(std::lround(left / k));
        const int bar_y = static_cast<int>(std::lround(strip_top / k));
        const int width = std::min(menubar_x1_ - menubar_x0_, g.w);
        const int bar_right = left + static_cast<int>(std::lround(width * k));
        bool over_space = cur.x >= left && cur.x < right &&
                          (room ? (cur.y >= strip_top && cur.y < top) : (cur.y >= wa.top && cur.y <= wa.top + 1));
        // No room above (maximized window): the bar would cover the app's own toolbar, tabs and
        // address field, which sit at the very top. Show it only when the pointer rests against
        // the top edge, not every time it passes there on its way to the toolbar (#141).
        if (!room && over_space && !shown) {
            if (!edge_since || now_ms() - edge_last > 200) edge_since = now_ms();   // a new visit
            edge_last = now_ms();
            over_space = now_ms() - edge_since >= 450;
        }
        const bool over_bar = shown && cur.x >= left && cur.x < bar_right && cur.y >= strip_top && cur.y < strip_bottom;
        const bool over_zone = over_space || over_bar;
        bool menus_open = false;
        for (const auto& [wid, w] : wins_) menus_open |= w.menubar_child;
        const int64_t t = now_ms();
        if (over_zone || menus_open || t - menubar_click_ms_.load() < 600) hover_until = t + 250;
        if (t > hover_until) { hide(); continue; }
        // Show, or follow the window / the app's menus.
        const std::pair<int, int> want_off{bar_x - menubar_x0_, bar_y};
        auto bar = wins_.find(kMenuBarWid);
        const bool changed = bar == wins_.end() || menubar_pid_ != g.pid || menubar_off_ != want_off ||
                             bar->second.x != menubar_x0_ || bar->second.w != width || bar->second.h != menubar_h_;
        if (!changed) continue;
        if (menubar_pid_ != g.pid && shown) { compositor_.destroy_window(kIdBase | kMenuBarWid); wins_.erase(kMenuBarWid); }
        menubar_pid_ = g.pid;
        menubar_off_ = want_off;
        GuestWin& b = wins_[kMenuBarWid];
        b.wid = kMenuBarWid; b.pid = g.pid; b.layer = 25; b.owner = g.owner; b.bundle = g.bundle;
        b.x = menubar_x0_; b.y = 0; b.w = width; b.h = menubar_h_;
        b.z = 1 << 30;                    // in front of everything in the runtime, like the real bar
        b.changed_ms = 0; b.last_hash = 0;
        sync_host_window(b);
        for (auto& [wid, w] : wins_) if (w.menubar_child) sync_host_window(w);
    }
}

void WindowStreamer::on_resize_drag(uint64_t window_id, int phase, int edge, int x, int y, int w, int h) {
    // macOS resizes its own window: the pointer presses on the window's edge, follows the
    // Windows edge, and releases with it. Live, native resizing with the app's own minimum and
    // fixed sizes; no Accessibility permission needed. Points are 1 pt inside the edge (macOS'
    // resize band straddles it), so a window that can't be resized only gets a click on its
    // border.
    GuestWin g;
    if (!lookup(window_id, g) || !app_layer(g.layer) || g.w <= 2 || g.h <= 2) return;
    std::pair<int, int> off{0, 0};
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (auto it = pid_offset_.find(g.pid); it != pid_offset_.end()) off = it->second;
    }
    const bool left = edge == WMSZ_LEFT || edge == WMSZ_BOTTOMLEFT;
    const bool right = edge == WMSZ_RIGHT || edge == WMSZ_BOTTOMRIGHT;
    const bool bottom = edge == WMSZ_BOTTOM || edge == WMSZ_BOTTOMLEFT || edge == WMSZ_BOTTOMRIGHT;
    if (!left && !right && !bottom) return;
    auto grab = [&](int rx, int ry, int rw, int rh, int& px, int& py) {
        px = left ? rx : right ? rx + rw - 1 : rx + rw / 2;
        py = bottom ? ry + rh - 1 : ry + rh / 2;
    };
    int px = 0, py = 0;
    if (phase == 0) {
        grab(g.x, g.y, g.w, g.h, px, py);
        {
            std::lock_guard<std::mutex> lk(mu_);
            resize_anchor_ = {px, py};
            resize_window_ = window_id;
        }
        queue_abs(px, py);
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}");
        // The first Windows step usually already moved the edge.
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        if (resize_window_ != window_id) return;
    }
    // Target rectangle in runtime coordinates (the Windows window sits at runtime + offset).
    grab(x - off.first, y - off.second, w, h, px, py);
    queue_abs(px, py);
    if (phase == 2) {
        queue_events("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}");
        std::lock_guard<std::mutex> lk(mu_);
        resize_window_ = 0;
        resize_end_ms_ = now_ms();
        last_press_ms_ = now_ms();   // fast frames while the app redraws at its new size
    }
}

bool WindowStreamer::on_window_action(const proto::WindowActionEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return (ev.window_id & kIdBase) != 0;
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Focus)) {
        release_held_input(false);
        if (app_layer(g.layer)) focused_host_id_.store(ev.window_id);
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Focus) && app_layer(g.layer) && !g.bundle.empty()) {
        // A real pointer press can focus naturally; injecting another click first
        // would turn an ordinary title-bar click into a double-click.
        if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) focus_guest_window(g);
        return true;
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Move)) {
        // Moved natively on Windows: the runtime window stays put; remember the new offset
        // so later geometry updates from the runtime keep the Windows position.
        if (app_layer(g.layer)) {
            std::lock_guard<std::mutex> lk(mu_);
            pid_offset_[g.pid] = {ev.arg1 - g.x, ev.arg2 - g.y};
        }
        return true;
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Maximize) ||
        ev.action == static_cast<uint32_t>(proto::WindowActionKind::Restore)) {
        // WSM's fullscreen (green button, F11) started or ended.
        if (app_layer(g.layer)) set_host_fullscreen(g, ev.action == static_cast<uint32_t>(proto::WindowActionKind::Maximize));
        return true;
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Resize)) {
        // Windows gave the window a new size itself (Snap, Maximize, Move and resize from the
        // window menu): the Mac window takes that size, staying on the runtime's screen. The
        // Windows window keeps its place (its WM_MOVE already set the offset).
        if (!app_layer(g.layer) || ev.arg1 < 40 || ev.arg2 < 40) return true;
        int sw = 0, sh = 0, top = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (resize_window_ || now_ms() - resize_end_ms_ < 1000 || host_fullscreen_.count(g.wid)) return true;
            sw = screen_w_; sh = screen_h_;
            top = menubar_h_ > 0 ? menubar_h_ : 30;
        }
        if (std::abs(ev.arg1 - g.w) <= 4 && std::abs(ev.arg2 - g.h) <= 4) return true;
        Place p;
        p.wid = g.wid;
        p.w = std::min(ev.arg1, sw);
        p.h = std::min(ev.arg2, sh - top);
        p.x = std::clamp(g.x, 0, std::max(0, sw - p.w));
        p.y = std::clamp(g.y, top, std::max(top, sh - p.h));
        request_place(p);
        return true;
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Close)) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            user_close_ms_[g.pid] = now_ms();
        }
        // Click the window's red button. The old title-bar centre click plus Command+W failed
        // when the centre held a control (Tahoe Calculator's sidebar button, A2-5 RC T2).
        WindowGeometry geo;
        std::vector<FocusBounds> windows;
        {
            std::lock_guard<std::mutex> lk(mu_);
            geo = geometry_;
            for (const auto& [wid, w] : wins_) if (wid != kMenuBarWid) windows.push_back({w.x, w.y, w.w, w.h, w.z});
        }
        const std::pair<int, int> red = close_button(geo, g.min_x, g.min_y);
        const int x = g.x + red.first, y = g.y + red.second;
        auto click = [this](int cx, int cy) {
            queue_abs(cx, cy);
            queue_events("E{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}");
            queue_events("E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}");
        };
        const ClosePlan plan = close_plan(geo, g.buttons_seen, guest_point_covered(x, y, g.z, windows), g.min_x, g.min_y);
        if (!app_layer(g.layer) || g.bundle.empty() || !plan.raise_first) { click(x, y); return true; }
        // Another window covers the red button, or the window's buttons were never seen: bring
        // the app to the front first (a title-bar click to raise it could again hit a control),
        // then click.
        std::thread([this, bundle = g.bundle, wid = g.wid, seen = g.buttons_seen, geo, x, y, click] {
            quick(gui_open_command(bundle), nullptr, 15000);
            if (seen) { Sleep(300); click(x, y); return; }
            // Up to ~500 ms for a frame of the window in front that shows the coloured buttons;
            // then the red button from the measured centre, else the seed spot (as before).
            int cx = x, cy = y;
            for (int waited = 0; waited < 500; waited += 50) {
                Sleep(50);
                std::lock_guard<std::mutex> lk(mu_);
                const auto w = wins_.find(wid);
                if (w == wins_.end()) return;   // closed meanwhile: nothing to click
                if (!w->second.buttons_seen) continue;
                const std::pair<int, int> spot = close_plan(geo, true, false, w->second.min_x, w->second.min_y).spot;
                cx = w->second.x + spot.first;
                cy = w->second.y + spot.second;
                break;
            }
            click(cx, cy);
        }).detach();
    }
    return true;
}

void WindowStreamer::set_host_fullscreen(const GuestWin& g, bool on) {
    const uint64_t id = kIdBase | g.wid;
    Place p;
    p.wid = g.wid;
    p.has_host = true;
    if (on) {
        // Fill the runtime's screen below its menu bar, shown 1:1 on the monitor. Menus and
        // sheets of the app then open where the monitor shows them.
        int l = 0, t = 0, r = 0, b = 0;
        const float k = compositor_.ui_scale();
        if (compositor_.window_screen_rect(id, l, t, r, b)) { p.host_x = std::lround(l / k); p.host_y = std::lround(t / k); }
        std::lock_guard<std::mutex> lk(mu_);
        if (host_fullscreen_.count(g.wid)) return;
        const auto off = pid_offset_.count(g.pid) ? pid_offset_[g.pid] : std::make_pair(0, 0);
        host_fullscreen_[g.wid] = {g.x, g.y, g.w, g.h, g.x + off.first, g.y + off.second};
        const int top = menubar_h_ > 0 ? menubar_h_ : 30;
        p.x = 0; p.y = top; p.w = screen_w_; p.h = screen_h_ - top;
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = host_fullscreen_.find(g.wid);
        if (it == host_fullscreen_.end()) return;
        const SavedFrame s = it->second;
        host_fullscreen_.erase(it);
        p.x = s.x; p.y = s.y; p.w = s.w; p.h = s.h;
        p.host_x = s.host_x; p.host_y = s.host_y;
    }
    request_place(p);
}

void WindowStreamer::request_place(const Place& p) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        place_req_[p.wid] = p;
        if (place_busy_) return;
        place_busy_ = true;
    }
    std::thread([this] {
        for (;;) {
            // Windows sends a few sizes in a row (Snap animates): act on the last one.
            Sleep(150);
            Place next;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (place_req_.empty() || !running_.load()) { place_req_.clear(); place_busy_ = false; return; }
                next = place_req_.begin()->second;
                place_req_.erase(place_req_.begin());
            }
            drag_place(next);
        }
    }).detach();
}

void WindowStreamer::drag_place(const Place& p) {
    // No Accessibility permission in the runtime: the window is moved by its title bar and sized
    // by its bottom-right corner with the pointer, as a person would.
    for (int i = 0; i < 40; ++i) {
        std::lock_guard<std::mutex> hk(held_mu_);
        if (!held_buttons_) break;
        if (i == 39) return;
        Sleep(50);
    }
    GuestWin g;
    int sw = 0, sh = 0;
    std::pair<int, int> off{0, 0};
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = wins_.find(p.wid);
        if (it == wins_.end() || resize_window_) return;
        g = it->second;
        sw = screen_w_; sh = screen_h_;
        if (auto o = pid_offset_.find(g.pid); o != pid_offset_.end()) off = o->second;
    }
    const int hx = p.has_host ? p.host_x : g.x + off.first;
    const int hy = p.has_host ? p.host_y : g.y + off.second;
    auto current = [&](GuestWin& out) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = wins_.find(p.wid);
        if (it == wins_.end()) return false;
        out = it->second;
        return true;
    };
    auto wait_for = [&](auto done) {
        for (int i = 0; i < 30; ++i) {
            Sleep(50);
            GuestWin c;
            if (!current(c)) return false;
            g = c;
            if (done(c)) return true;
        }
        return true;
    };
    const std::string down = "E{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}";
    const std::string up = "E{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"left\"}}";
    constexpr int kSteps = 8;
    // Only the edges, 1 pt inside (as on_resize_drag). The title bar is no use: in apps with a
    // unified toolbar its middle is a search field or buttons (Music: the press went into its
    // search field and the window never moved), and Tahoe's rounded corners lie outside the
    // resize band (a corner press dragged the whole window).
    auto edge_drag = [&](int sx, int sy, int ex, int ey) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            resize_window_ = kIdBase | p.wid;   // live frames while it grows (capture_loop)
        }
        // The pointer rests on the edge before the press: a press sent right after a jump
        // landed where the previous drag had ended (the left edge was dragged twice, down to
        // the app's minimum size), and macOS picks the resize cursor on hover.
        queue_abs(sx + (sx > ex ? 1 : sx < ex ? -1 : 0), sy + (sy > ey ? 1 : sy < ey ? -1 : 0));
        Sleep(80);
        queue_abs(sx, sy);
        Sleep(60);
        queue_events(down);
        Sleep(30);
        for (int s = 1; s <= kSteps; ++s) {
            Sleep(16);
            queue_abs(sx + (ex - sx) * s / kSteps, sy + (ey - sy) * s / kSteps);
        }
        Sleep(60);
        queue_events(up);
        Sleep(60);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (resize_window_ == (kIdBase | p.wid)) resize_window_ = 0;
        }
    };
    {
        // The Windows window keeps its origin while the Mac window changes under it.
        std::lock_guard<std::mutex> lk(mu_);
        pid_offset_[g.pid] = {hx - p.x, hy - p.y};
    }
    const int tr = std::min(p.x + p.w, sw), tb = std::min(p.y + p.h, sh);
    // A point of the edge no other window covers (a press there would go to that window),
    // from the middle outwards, away from the rounded corners. x or y fixed (the other -1).
    auto free_on_edge = [&](int fx, int fy, int from, int to) -> std::optional<int> {
        std::vector<FocusBounds> stack;
        int z = g.z;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& [wid, w] : wins_) if (wid != kMenuBarWid) stack.push_back({w.x, w.y, w.w, w.h, w.z});
            if (auto it = wins_.find(p.wid); it != wins_.end()) z = it->second.z;
        }
        const int mid = (from + to) / 2, reach = (to - from) / 2 - 30;
        for (int d = 0; d <= reach; d += 12)
            for (int c : {mid - d, mid + d}) {
                const int x = fx >= 0 ? fx : c, y = fy >= 0 ? fy : c;
                if (x >= 0 && y >= 0 && x < sw && y < sh && !guest_point_covered(x, y, z, stack)) return c;
            }
        return std::nullopt;
    };
    // Edges that grow the window first, then those that shrink it: the app's minimum size is
    // never hit on the way, and the target lies on the screen.
    for (int pass = 0; pass < 2; ++pass) {
        const bool grow = pass == 0;
        if (g.x != p.x && (p.x < g.x) == grow) {
            if (auto y = free_on_edge(g.x, -1, g.y, g.y + g.h)) {
                edge_drag(g.x, *y, p.x, *y);
                wait_for([&](const GuestWin& c) { return std::abs(c.x - p.x) <= 2; });
            }
        }
        if (g.y != p.y && (p.y < g.y) == grow) {
            if (auto x = free_on_edge(-1, g.y, g.x, g.x + g.w)) {
                edge_drag(*x, g.y, *x, p.y);
                wait_for([&](const GuestWin& c) { return std::abs(c.y - p.y) <= 2; });
            }
        }
        if (std::abs(g.x + g.w - tr) > 2 && (tr > g.x + g.w) == grow) {
            if (auto y = free_on_edge(g.x + g.w - 1, -1, g.y, g.y + g.h)) {
                edge_drag(g.x + g.w - 1, *y, tr - 1, *y);
                wait_for([&](const GuestWin& c) { return std::abs(c.x + c.w - tr) <= 2; });
            }
        }
        if (std::abs(g.y + g.h - tb) > 2 && (tb > g.y + g.h) == grow) {
            if (auto x = free_on_edge(-1, g.y + g.h - 1, g.x, g.x + g.w)) {
                edge_drag(*x, g.y + g.h - 1, *x, tb - 1);
                wait_for([&](const GuestWin& c) { return std::abs(c.y + c.h - tb) <= 2; });
            }
        }
    }
    last_press_ms_ = now_ms();   // fast frames while the app redraws
    std::lock_guard<std::mutex> lk(mu_);
    auto it = wins_.find(p.wid);
    if (it == wins_.end()) return;
    // Wherever macOS let it go (minimum sizes, the screen's edge): the Windows window keeps its
    // origin and takes the size the app really has.
    pid_offset_[it->second.pid] = {hx - it->second.x, hy - it->second.y};
    it->second.last_hash = 0;
    sync_host_window(it->second);
}

// Caller holds mu_.
void WindowStreamer::leave_native_fullscreen() {
    // Per app: macOS shows a second full-screen window during the transition, and a second
    // Control+Command+F would put the app straight back.
    for (auto it = native_fs_.begin(); it != native_fs_.end();)
        it = now_ms() - it->second.first > 60000 ? native_fs_.erase(it) : std::next(it);
    for (const auto& [wid, g] : wins_) {
        if (wid == kMenuBarWid || g.layer != 0 || g.bundle.empty() || g.bundle == "com.apple.finder") continue;
        if (g.x != 0 || g.y != 0 || g.w < screen_w_ || g.h < screen_h_ || host_fullscreen_.count(wid)) continue;
        auto& [last, tries] = native_fs_[g.pid];
        if (tries >= 3 || now_ms() - last < 6000) continue;
        last = now_ms(); ++tries;
        const uint64_t id = kIdBase | wid;
        std::thread([this, id] {
            // Control+Command+F: the app is frontmost in its full-screen Space.
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"ctrl\"}}}");
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"meta_l\"}}}");
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"f\"}}}");
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"f\"}}}");
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"meta_l\"}}}");
            queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"ctrl\"}}}");
            // macOS animates out of the Space (~1 s); then the user still gets a fullscreen app,
            // WSM's own (the Mac window fills the screen, the Windows window the monitor).
            for (int i = 0; i < 40; ++i) {
                Sleep(100);
                GuestWin g;
                if (!lookup(id, g)) return;
                std::lock_guard<std::mutex> lk(mu_);
                if (g.x != 0 || g.y != 0 || g.w < screen_w_ || g.h < screen_h_) break;
                if (i == 39) return;
            }
            // Drags during the animation are ignored: wait until the frame has been still.
            GuestWin last;
            int64_t still_since = now_ms();
            for (int i = 0; i < 60 && now_ms() - still_since < 900; ++i) {
                Sleep(100);
                GuestWin g;
                if (!lookup(id, g)) return;
                if (g.x != last.x || g.y != last.y || g.w != last.w || g.h != last.h) { last = g; still_since = now_ms(); }
            }
            compositor_.set_fullscreen(id, true);
        }).detach();
    }
}

} // namespace wsm::runtime
