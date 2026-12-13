#include "wsm/child_processes.hpp"
#include "wsm/clipboard_bridge.hpp"
#include "wsm/product.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/resource_change.hpp"
#include "wsm/stream_dirty.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/setup_assistant.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/runtime_desktop.hpp"
#include "wsm/window_pixels.hpp"
#include "wsm/input_batches.hpp"
#include "wsm/window_focus.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/paths.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/text_channel.hpp"

#include <nlohmann/json.hpp>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <charconv>
#include <climits>
#include <tuple>
#include <cstdlib>
#include <cctype>
#include <set>

namespace wsm::runtime {

namespace {

namespace fs = std::filesystem;

// logs/window-stream.log, a local-time stamp on each line: without it the lines could not be
// matched to a boot (bug found 2026-12-09).
// Security review I1: every text for the guest (a key, an IBus commit) is valid UTF-8 within kTextMax.
bool text_ok(const std::string& s) { return !s.empty() && s.size() <= kTextMax && valid_utf8(s); }

std::ofstream stream_log(const std::string& root) {
    std::ofstream o(fs::path(root) / "logs" / "window-stream.log", std::ios::app);
    const std::time_t now = std::time(nullptr);
    std::tm t{};
    localtime_r(&now, &t);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S ", &t);
    o << stamp;
    return o;
}

// Strict base64 (padding optional at the end); nullopt on any other character.
std::optional<std::string> b64_decode(std::string_view in) {
    static const auto table = [] {
        std::array<int8_t, 256> t{};
        t.fill(-1);
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) t[static_cast<unsigned char>(a[i])] = static_cast<int8_t>(i);
        return t;
    }();
    while (!in.empty() && in.back() == '=') in.remove_suffix(1);
    std::string out;
    out.reserve(in.size() * 3 / 4);
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (table[c] < 0) return std::nullopt;
        val = ((val << 6) + table[c]) & 0xFFFFFF;
        bits += 6;
        if (bits >= 0) { out.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

std::string b64_encode(const std::string& in) {
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = ((val << 8) + c) & 0xFFFFFF; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

// One UTF-8 code point at s[i]: its value and length, or nullopt (overlong, surrogate, > U+10FFFF, cut).
std::optional<std::pair<uint32_t, size_t>> utf8_at(std::string_view s, size_t i) {
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    if (c < 0x80) return std::pair<uint32_t, size_t>{c, 1};
    const size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
    if (n == 0 || c > 0xF4 || i + n > s.size()) return std::nullopt;
    uint32_t cp = c & (0x7F >> n);
    for (size_t k = 1; k < n; ++k) {
        if ((b(i + k) & 0xC0) != 0x80) return std::nullopt;
        cp = (cp << 6) | (b(i + k) & 0x3F);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return std::nullopt;
    return std::pair<uint32_t, size_t>{cp, n};
}

// A decimal int in [lo, hi]; nullopt for anything else (empty, sign only, junk, overflow).
std::optional<long long> num(std::string_view s, long long lo, long long hi) {
    if (s.empty() || s.size() > 12) return std::nullopt;
    size_t i = s[0] == '-' ? 1 : 0;
    if (i == s.size()) return std::nullopt;
    long long v = 0;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
        v = v * 10 + (s[i] - '0');
    }
    if (s[0] == '-') v = -v;
    if (v < lo || v > hi) return std::nullopt;
    return v;
}

constexpr size_t kWatchLineMax = 1 << 20;
constexpr size_t kClipLineMax = 2 + (kClipboardMax + 2) / 3 * 4;   // "C " + base64 of kClipboardMax bytes
constexpr size_t kMaxEntries = 512;
constexpr long long kMaxSide = 16384;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// write() with SIGPIPE held back: a guest ssh that exited must not kill quinced.
bool write_all(int fd, std::string_view data) {
    sigset_t pipe_set, old_set;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set);
    bool ok = true;
    while (!data.empty()) {
        const ssize_t w = write(fd, data.data(), data.size());
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { ok = false; break; }
        data.remove_prefix(static_cast<size_t>(w));
    }
    timespec zero{};
    while (sigtimedwait(&pipe_set, nullptr, &zero) > 0) {}
    pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
    return ok;
}

// The local P6 screendump file: private to us before QEMU writes it (mode 0600).
bool prepare_private_file(const std::string& path) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    const bool ok = fchmod(fd, 0600) == 0;
    ::close(fd);
    return ok;
}

// A P6 PPM (as QEMU's screendump writes it): w, h within 1..8192, maxval 255. RGB into px.
bool read_ppm(const std::string& path, int min_w, int min_h, std::vector<uint8_t>& px, int& w, int& h) {
    std::ifstream f(path, std::ios::binary);
    std::string magic;
    int maxv = 0;
    w = h = 0;
    if (!(f >> magic >> w >> h >> maxv)) return false;
    f.get();
    if (magic != "P6" || w < min_w || h < min_h || w > 8192 || h > 8192 || maxv != 255) return false;
    px.resize(static_cast<size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
    return static_cast<size_t>(f.gcount()) == px.size();
}

} // namespace

bool valid_utf8(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const auto u = utf8_at(s, i);
        if (!u) return false;
        i += u->second;
    }
    return true;
}


std::string sanitize_owner(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const auto u = utf8_at(s, i);
        if (!u) { out += "\xEF\xBF\xBD"; ++i; continue; }
        const uint32_t cp = u->first;
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) out += ' ';
        else if (cp == 0xAD || cp == 0x61C || cp == 0x180E || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
                 (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF || (cp >= 0xFFF9 && cp <= 0xFFFB)) {
            // format characters (bidi overrides, zero-width): dropped, so a title cannot spoof another
        }
        else out.append(s.substr(i, u->second));
        i += u->second;
    }
    const size_t a = out.find_first_not_of(' ');
    if (a == std::string::npos) return {};
    return out.substr(a, out.find_last_not_of(' ') - a + 1);
}

std::string app_id_for(std::string_view bundle) {
    return std::string(wsm::product::kAppIdPrefix) + (valid_desktop_bundle_id(bundle) ? std::string(bundle) : std::string("unknown"));
}

WatchEvent parse_watch_line(std::string_view line) {
    WatchEvent e{WatchEvent::Bad};
    if (line.size() > (line.rfind("C ", 0) == 0 ? kClipLineMax : kWatchLineMax)) return e;
    if (line == "K") { e.kind = WatchEvent::Keepalive; return e; }
    if (line == "\x01") { e.kind = WatchEvent::Disconnect; return e; }
    if (line == "A 0" || line == "A 1") { e.kind = WatchEvent::Setup; e.setup = line[2] == '1'; return e; }
    if (line.rfind("S ", 0) == 0) {
        const auto sp = line.find(' ', 2);
        if (sp == std::string_view::npos) return e;
        const auto w = num(line.substr(2, sp - 2), 1, kMaxSide), h = num(line.substr(sp + 1), 1, kMaxSide);
        if (!w || !h) return e;
        e.kind = WatchEvent::Screen; e.w = static_cast<int>(*w); e.h = static_cast<int>(*h);
        return e;
    }
    if (line.rfind("C ", 0) == 0) {
        auto text = b64_decode(line.substr(2));
        if (!text || text->empty() || text->size() > kClipboardMax || !valid_utf8(*text)) return e;   // the JXA never sends ""
        e.kind = WatchEvent::Clipboard; e.text = std::move(*text);
        return e;
    }
    if (line != "W" && line.rfind("W ", 0) != 0) return e;
    std::string_view rest = line.size() > 2 ? line.substr(2) : std::string_view();
    while (!rest.empty()) {
        const size_t semi = rest.find(';');
        std::string_view item = rest.substr(0, semi);
        rest = semi == std::string_view::npos ? std::string_view() : rest.substr(semi + 1);
        if (e.wins.size() == kMaxEntries) return WatchEvent{WatchEvent::Bad};
        std::vector<std::string_view> f;
        for (size_t b = 0; f.size() < 9;) {
            const size_t bar = item.find('|', b);
            f.push_back(item.substr(b, bar == std::string_view::npos ? std::string_view::npos : bar - b));
            if (bar == std::string_view::npos) break;
            b = bar + 1;
        }
        if (f.size() < 8) continue;
        const auto wid = num(f[0], 1, UINT32_MAX), pid = num(f[1], 0, UINT32_MAX), layer = num(f[2], INT_MIN, INT_MAX);
        const auto x = num(f[3], -kMaxSide, kMaxSide), y = num(f[4], -kMaxSide, kMaxSide);
        const auto w = num(f[5], 1, kMaxSide), h = num(f[6], 1, kMaxSide);
        if (!wid || !pid || !layer || !x || !y || !w || !h) continue;
        GuestWinInfo g{static_cast<uint32_t>(*wid), static_cast<uint32_t>(*pid), static_cast<int>(*layer), static_cast<int>(*x),
                       static_cast<int>(*y), static_cast<int>(*w), static_cast<int>(*h), sanitize_owner(f[7]), {}};
        if (g.owner.size() > 256) {   // cut at a code point boundary (sanitize_owner left valid UTF-8)
            size_t cut = 256;
            while (cut > 0 && (static_cast<unsigned char>(g.owner[cut]) & 0xC0) == 0x80) --cut;
            g.owner.resize(cut);
        }
        if (f.size() > 8 && valid_bundle_id(f[8])) g.bundle = std::string(f[8]);
        e.wins.push_back(std::move(g));
    }
    e.kind = WatchEvent::Windows;
    return e;
}

namespace {
// The PNG's chunk structure, before desktop image loaders ever read guest bytes: the signature,
// IHDR first (13 bytes, sides 1..1024), every chunk inside the body, IEND last.
// CRCs and pixel data are not checked.
bool png_shape_ok(std::string_view b) {
    const auto be = [&](size_t at) {
        return (uint32_t(uint8_t(b[at])) << 24) | (uint32_t(uint8_t(b[at + 1])) << 16) | (uint32_t(uint8_t(b[at + 2])) << 8) | uint8_t(b[at + 3]);
    };
    if (b.size() < 8 + 25 + 12 || b.substr(0, 8) != std::string_view("\x89PNG\r\n\x1a\n", 8)) return false;
    if (be(8) != 13 || b.substr(12, 4) != "IHDR") return false;
    const uint32_t w = be(16), h = be(20);
    if (w < 1 || h < 1 || w > 1024 || h > 1024) return false;
    for (size_t at = 8, n = 0; at + 12 <= b.size() && n < 4096; ++n) {
        const uint32_t len = be(at);
        if (len > b.size() - at - 12) return false;
        if (b.substr(at + 4, 4) == "IEND") return len == 0 && at + 12 == b.size();
        at += 12 + len;
    }
    return false;
}
} // namespace

int extract_icon_tar(std::string_view tar, const std::filesystem::path& dir) {
    constexpr size_t kIconMax = 8u << 20;
    int written = 0;
    for (size_t at = 0; at + 512 <= tar.size();) {
        const std::string_view h = tar.substr(at, 512);
        if (h.find_first_not_of('\0') == std::string_view::npos) return written;   // end of archive
        if (h.substr(257, 5) != "ustar") return -1;
        long long bytes = 0;   // octal, NUL- or space-terminated; base-256 (huge) sizes are refused
        bool digits = false;
        for (char c : h.substr(124, 12)) {
            if (c == '\0' || c == ' ') { if (digits) break; continue; }
            if (c < '0' || c > '7') return -1;
            bytes = bytes * 8 + (c - '0');
            digits = true;
        }
        if (!digits) return -1;
        const size_t data = at + 512, next = data + (static_cast<size_t>(bytes) + 511) / 512 * 512;
        if (static_cast<size_t>(bytes) > tar.size() - data) return -1;
        std::string name(h.substr(0, 100).substr(0, h.substr(0, 100).find('\0')));
        if (name.rfind("./", 0) == 0) name.erase(0, 2);
        const char type = h[156];
        const std::string_view body = tar.substr(data, static_cast<size_t>(bytes));
        const bool png_name = name.size() > 4 && name.compare(name.size() - 4, 4, ".png") == 0 &&
                              valid_bundle_id(std::string_view(name).substr(0, name.size() - 4));
        if ((type == '0' || type == '\0') && h[345] == '\0' && png_name && body.size() <= kIconMax && png_shape_ok(body)) {
            // A temp file renamed into place: a failed write never leaves a cut icon.
            const fs::path tmp = dir / (name + ".part");
            const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
            if (fd >= 0) {
                const bool ok = write_all(fd, body) && ::close(fd) == 0;
                if (ok && ::rename(tmp.c_str(), (dir / name).c_str()) == 0) ++written;
                else ::unlink(tmp.c_str());
            }
        }
        at = next;
    }
    return written;
}

namespace {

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
      var d = (t && t.length > 0) ? t.dataUsingEncoding($.NSUTF8StringEncoding) : null;
      if (d && d.length > 0 && d.length <= 1000000)   // the host's cap, in UTF-8 bytes (kClipboardMax)
        out("C " + ObjC.unwrap(d.base64EncodedStringWithOptions(0)));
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

void replace_once(std::string& s, std::string_view from, std::string_view to) {
    const auto at = s.find(from);
    if (at == std::string::npos) std::abort();   // kWindowScript changed: update window_script(true)
    s.replace(at, from.size(), to);
}

} // namespace

std::string window_script(bool quiet, bool skip_transient) {
    std::string s = kWindowScript;
    if (skip_transient) {   // P6 N2b: Quince's own typed text is never sent; pbKey stays, so the restore sends nothing either
        replace_once(s, "while (true) {", "function pbTransient() { var ty = pb.types; return !!(ty && !ty.isNil() && ty.containsObject(\"org.nspasteboard.TransientType\")); }\nwhile (true) {");
        replace_once(s, "if (key != pbKey) {", "if (key != pbKey && !pbTransient()) {");
    }
    if (!quiet) return s;
    replace_once(s, "pbKey = null, pbTick = 0;", "pbKey = null, pbLast = 0, changedAt = 0;");
    replace_once(s, "if (++pbTick % 6 == 0) {", "var now = Date.now();\n  if (now - pbLast >= 300 || now < pbLast) {\n    pbLast = now;");
    replace_once(s, "  if (s != last || ++n % 80 == 0)", "  if (s != last) changedAt = now;\n  if (s != last || ++n % 80 == 0)");
    replace_once(s, "  delay(0.05);\n}", "  if (now - changedAt < 2000) delay(0.05); else delay(0.25);\n}");
    return s;
}

WindowStreamer::WindowStreamer(desktop::WindowSink& sink, std::string wsm_root, std::function<std::optional<GuestSsh>()> ssh,
                               GuestLink& link)
    : sink_(sink), ssh_(std::move(ssh)), link_(link),
      spawn_([](const std::vector<std::string>& argv, int* out, int* in, bool merge) { return detail::spawn_ssh(argv, out, in, merge); }),
      root_(std::move(wsm_root)) {
    // The per-frame screendump stays in the private 0700 runtime socket dir (never the data drive,
    // so frame captures don't compete with macOS's own disk reads).
    const std::string dir = runtime_socket_dir(root_);
    ppm_path_ = dir.empty() ? std::string() : dir + "/wsm-cap.ppm";
    text_out_ = [this](uint64_t id, std::string t) { send_text(id, std::move(t)); };   // P6 N2b
}

WindowStreamer::~WindowStreamer() { stop(); }

pid_t WindowStreamer::spawn_tracked(const std::vector<std::string>& argv, int* out, int* in, bool merge) const {
    std::lock_guard<std::mutex> lk(live_mu_);   // stop() can't miss a child started meanwhile
    if (stopping_.load()) { errno = ECANCELED; return -1; }
    const pid_t pid = spawn_(argv, out, in, merge);
    if (pid > 0) live_.insert(pid);
    return pid;
}

void WindowStreamer::untrack(pid_t pid) const {
    std::lock_guard<std::mutex> lk(live_mu_);
    live_.erase(pid);
}

bool WindowStreamer::idle(int ms) {
    std::unique_lock<std::mutex> lk(stop_mu_);
    stop_cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return !running_.load(); });
    return running_.load();
}

bool WindowStreamer::helper(std::function<void()> f) {
    std::lock_guard<std::mutex> lk(helpers_mu_);
    if (stopping_.load()) return false;
    // Join the helpers that finished, so a long-running quinced keeps only the live ones.
    for (auto it = helpers_.begin(); it != helpers_.end();) {
        if (it->done->load()) { it->thread.join(); it = helpers_.erase(it); }
        else ++it;
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    helpers_.push_back({std::thread([f = std::move(f), done] { f(); done->store(true); }), done});
    return true;
}

size_t WindowStreamer::helper_count() {
    std::lock_guard<std::mutex> lk(helpers_mu_);
    std::erase_if(helpers_, [](Helper& h) { if (!h.done->load()) return false; h.thread.join(); return true; });
    return helpers_.size();
}

int WindowStreamer::guest_exec(const std::string& command, std::string* out, uint32_t timeout_ms,
                               const std::function<void(const std::string&)>& on_line) const {
    last_activity_ms_.store(now_ms());
    struct Touch { std::atomic<int64_t>& t; ~Touch() { t.store(now_ms()); } } touch{last_activity_ms_};
    if (out) out->clear();
    const auto g = ssh_();
    if (!g) return -1;
    // Security review DI1: on_line gets lines cut at kMaxGuestLine; out keeps at most kMaxGuestOutput bytes.
    GuestLines lines(on_line);
    std::function<void(std::string_view)> sink;
    if (out || on_line) sink = [&](std::string_view d) {
        if (on_line) lines.feed(d);
        if (out) append_guest_output(*out, d);
    };
    pid_t mine = -1;
    const GuestSpawn spawn = [&](const std::vector<std::string>& argv, int* o, int* i, bool merge) {
        return mine = spawn_tracked(argv, o, i, merge);
    };
    const int rc = detail::guest_run(*g, command, timeout_ms, sink, nullptr, true, -1, &spawn);
    if (on_line) lines.finish();
    if (mine > 0) untrack(mine);
    return rc;
}

// scp with P1's guest options (-p becomes scp's -P). Only once the host key is pinned (the watch
// session pinned it): scp never makes the first connection.
int WindowStreamer::scp(const std::string& from, const std::string& to, uint32_t timeout_ms) const {
    const auto g = ssh_();
    const auto exe = find_ssh_tool("scp", ssh_tool_directories());
    if (!g || exe.empty() || !guest_host_key_pinned(g->known_hosts)) return -1;
    std::vector<std::string> argv = {exe.string(), "-q"};
    for (const auto& a : guest_ssh_options(*g)) argv.push_back(a == "-p" ? "-P" : a);
    argv.insert(argv.end(), {"--", from, to});
    const pid_t pid = spawn_tracked(argv, nullptr, nullptr, false);
    if (pid <= 0) return -1;
    const auto rc = wait_owned(pid, std::chrono::milliseconds(timeout_ms));
    if (!rc) kill_owned(pid, std::chrono::milliseconds(200));
    untrack(pid);
    return rc.value_or(-1);
}

bool WindowStreamer::copy_to_guest(const std::string& local, const std::string& remote_rel) const {
    return scp(local, "wsm@127.0.0.1:" + remote_rel, 120 * 60 * 1000) == 0;   // a 12 GB Xcode archive on a slow disk
}

void WindowStreamer::kick() {
    kick_watch_.store(true);
    {
        std::lock_guard<std::mutex> lock(handle_mu_);
        if (watch_pid_ > 0) detail::signal_owned(watch_pid_, SIGTERM);
    }
    stop_cv_.notify_all();
}

void WindowStreamer::close_shell() {
    if (sh_in_ >= 0) ::close(sh_in_);
    if (sh_out_ >= 0) ::close(sh_out_);
    sh_in_ = sh_out_ = -1;
    if (const pid_t pid = sh_pid_.exchange(-1); pid > 0) {
        kill_owned(pid, std::chrono::milliseconds(200));
        untrack(pid);
    }
}

// One SSH session kept open with a shell on the other end: commands run in milliseconds
// instead of paying for a new SSH connection (~1 s) each time.
int WindowStreamer::quick(const std::string& command, std::string* out, uint32_t timeout_ms, bool counts_as_activity) {
    if (counts_as_activity) last_activity_ms_.store(now_ms());
    std::lock_guard<std::mutex> lk(sh_mu_);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (sh_pid_ > 0 && wait_owned(sh_pid_, std::chrono::milliseconds(0))) {   // the shell ended (now reaped)
            untrack(sh_pid_.exchange(-1));
            close_shell();
        }
        const auto g = ssh_();   // each command: the switch or the stored password may have changed
        if (!g) return -1;
        if (sh_pid_ <= 0) {
            const auto argv = detail::guest_argv(*g, "exec /bin/zsh -s", false);
            if (!argv) return -1;
            int in = -1, o = -1;
            const pid_t pid = spawn_tracked(*argv, &o, &in, false);
            if (pid <= 0) return -1;
            sh_pid_ = pid; sh_in_ = in; sh_out_ = o;
        }
        // Passwordless sudo off: the command runs in a subshell that reads the password line sent after it
        // (guest_sudo_wrap), so its sudo works and the password is gone from the shell once it ends.
        // The newline before ")" keeps a trailing comment in the command from swallowing it.
        const std::string line = g->sudo_password.empty()
            ? command + " 2>&1; echo \"__WSM_RC__ $?\"\n"
            : "(" + guest_sudo_wrap(*g, command) + "\n) 2>&1; echo \"__WSM_RC__ $?\"\n" + g->sudo_password + "\n";
        if (!write_all(sh_in_, line)) { close_shell(); continue; }
        std::string buf;
        const int64_t deadline = now_ms() + timeout_ms;
        bool died = false;
        while (!died) {
            const size_t m = buf.find("__WSM_RC__ ");
            if (m != std::string::npos && buf.find('\n', m) != std::string::npos) {
                const int rc = static_cast<int>(std::strtol(buf.c_str() + m + 11, nullptr, 10));
                if (out) *out = buf.substr(0, m);
                if (counts_as_activity) last_activity_ms_.store(now_ms());
                return rc;
            }
            const int64_t left = deadline - now_ms();
            if (left <= 0) { close_shell(); return -1; }   // stuck: start over next time
            pollfd p{sh_out_, POLLIN, 0};
            const int r = poll(&p, 1, static_cast<int>(std::min<int64_t>(left, 100)));
            if (r < 0 && errno != EINTR) { close_shell(); return -1; }
            if (r <= 0) continue;
            char tmp[4096];
            const ssize_t n = read(sh_out_, tmp, sizeof tmp);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { close_shell(); died = true; continue; }   // shell died: one more attempt
            if (!append_guest_output(buf, std::string_view(tmp, static_cast<size_t>(n)))) {   // security review DI1
                close_shell();
                return -1;
            }
        }
    }
    return -1;
}

void WindowStreamer::set_guest_clipboard(const std::string& text) {
    if (!clip_on_.load() || text.empty() || text.size() > kClipboardMax || !valid_utf8(text) || !watching_.load()) return;
    if (!clip_echo_.to_guest(text)) return;   // came from the guest
    {
        std::lock_guard<std::mutex> l(paste_mu_);
        paste_text_ = text;
        if (paste_busy_) return;   // the running worker takes it next
        paste_busy_ = true;
    }
    const bool started = helper([this] {
        for (;;) {
            std::string next;
            {
                std::lock_guard<std::mutex> l(paste_mu_);
                if (paste_text_.empty()) { paste_busy_ = false; return; }
                next.swap(paste_text_);
            }
            // The text goes on stdin, never into argv or a shell line.
            const auto g = ssh_();
            if (!g) continue;
            pid_t mine = -1;
            const GuestSpawn spawn = [&](const std::vector<std::string>& argv, int* o, int* i, bool merge) {
                return mine = spawn_tracked(argv, o, i, merge);
            };
            const int rc = detail::guest_run(*g, kGuestPasteCommand, 5000, nullptr, &next, true, -1, &spawn);
            if (rc != 0) stream_log(root_) << "clipboard: paste into the guest failed (exit " << rc << ")\n";
            if (mine > 0) untrack(mine);
        }
    });
    if (!started) { std::lock_guard<std::mutex> l(paste_mu_); paste_busy_ = false; }   // stopping: no worker
}

// P6 N2b. Called on the Wayland thread: it only queues. The input from now on waits (InputHold)
// until this text is pasted, so "aöb" arrives as a, ö, b.
void WindowStreamer::send_text(uint64_t id, std::string utf8) {
    if ((id & kIdBase) == 0 || !text_ok(utf8)) return;
    // Review I1: right after a helper failure, or with the queue full, the text is dropped at once and
    // no input waits for it.
    bool full;
    { std::lock_guard<std::mutex> lk(text_mu_); full = text_q_.size() >= kTextQueueMax; }
    if (full || now_ms() < text_fail_until_ms_.load()) { text_dropped(utf8.size(), full ? "queue full" : "helper failed"); return; }
    std::vector<std::string> mods;   // held in macOS when the text came: lifted around Command+V
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        for (const auto& [q, code] : held_keys_) if (is_modifier_qcode(q)) mods.push_back(q);
    }
    { std::lock_guard<std::mutex> lk(in_mu_); hold_.begin_text(); }
    {
        std::lock_guard<std::mutex> lk(text_mu_);
        if (!text_stop_) {
            text_q_.push_back({std::move(utf8), std::move(mods)});
            if (!text_thread_.joinable()) text_thread_ = std::thread([this] { text_worker(); });
            text_cv_.notify_one();
            return;
        }
    }
    std::lock_guard<std::mutex> lk(in_mu_);   // stopping: nothing is pasted, and no input waits for it
    hold_ = InputHold{};
}

// Lengths only, never the text; at most one line a minute.
void WindowStreamer::text_dropped(size_t bytes, const std::string& why) {
    {
        std::lock_guard<std::mutex> lk(text_mu_);
        if (now_ms() - text_log_ms_ < 60000) return;
        text_log_ms_ = now_ms();
    }
    stream_log(root_) << "text: dropped " << bytes << " bytes (" << why << ")\n";
}

void WindowStreamer::text_worker() {
    for (;;) {
        TextJob job;
        {
            std::unique_lock<std::mutex> lk(text_mu_);
            text_cv_.wait(lk, [this] { return text_stop_ || !text_q_.empty(); });
            if (text_stop_) return;
            job = std::move(text_q_.front());
            text_q_.pop_front();
        }
        std::string why;
        size_t left = job.text.size(), ends = 1;
        const int64_t t0 = now_ms();
        if (t0 < text_fail_until_ms_.load()) why = "helper failed";   // queued before the failure
        else for (const auto& chunk : text_chunks(job.text)) {
            if (!text_cmd("S " + b64_encode(chunk), why)) {
                std::string ignored;
                if (th_pid_ > 0) text_cmd("R", ignored);   // it may have saved the pasteboard already
                break;
            }
            for (const auto& [q, down] : paste_keys(job.mods))
                push_input(std::string("E{\"type\":\"key\",\"data\":{\"down\":") + (down ? "true" : "false") +
                           ",\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
            idle(kPasteSettleMs);
            left -= chunk.size();
            if (!text_cmd("R", why)) { why = "restore: " + why; break; }   // the helper restores at its EOF too
        }
        if (why.empty()) {   // review M4: one aggregate line a minute (latency for the owner session), no line per paste
            ++text_pastes_;
            text_max_ms_ = std::max(text_max_ms_, now_ms() - t0);
            if (now_ms() - text_stat_ms_ >= 60000) {
                stream_log(root_) << "text: " << text_pastes_ << " paste(s), max " << text_max_ms_ << " ms\n";
                text_pastes_ = 0; text_max_ms_ = 0; text_stat_ms_ = now_ms();
            }
        } else {
            // Never typed as positional keys instead: they could type other characters.
            if (why != "err" && why != "restore: err") {   // an "err" reply means the helper is alive; else it failed (review I1): drop every waiting text, fail fast for a while
                text_fail_until_ms_.store(now_ms() + kTextFailFastMs);
                std::deque<TextJob> rest;
                { std::lock_guard<std::mutex> lk(text_mu_); rest.swap(text_q_); }
                for (const auto& r : rest) left += r.text.size();
                ends += rest.size();
            }
            text_dropped(left, why);
        }
        std::vector<std::string> later;
        {
            std::lock_guard<std::mutex> lk(in_mu_);
            for (size_t i = 0; i < ends; ++i) hold_.end_text();
            later = hold_.release();
            for (auto& e : later) in_q_.push_back(std::move(e));
        }
        in_cv_.notify_one();
    }
}

// One command to the helper (started on first use and again after it ended); true on "ok".
bool WindowStreamer::text_cmd(const std::string& line, std::string& why) {
    if (th_pid_ > 0 && wait_owned(th_pid_, std::chrono::milliseconds(0))) {   // it ended (now reaped)
        untrack(th_pid_);
        th_pid_ = -1;
        close_text_helper();
    }
    if (th_pid_ <= 0) {
        const auto g = ssh_();
        const auto argv = g ? detail::guest_argv(*g, text_helper_command(), false) : std::nullopt;
        if (!argv) { why = "no guest"; return false; }
        int in = -1, o = -1;
        const pid_t pid = spawn_tracked(*argv, &o, &in, false);
        if (pid <= 0) { why = "no helper"; return false; }
        th_pid_ = pid; th_in_ = in; th_out_ = o; th_fresh_ = true;
        if (!write_all(th_in_, kTextHelperScript)) { close_text_helper(); why = "helper ended"; return false; }
    }
    // The text is on stdin only (base64), never in argv or a shell line.
    if (!write_all(th_in_, line + "\n")) { close_text_helper(); why = "helper ended"; return false; }
    std::string reply;
    const int64_t deadline = now_ms() + (th_fresh_ ? kTextHelperStartMs : kTextReplyMs);
    for (;;) {
        if (const size_t nl = reply.find('\n'); nl != std::string::npos) {
            th_fresh_ = false;
            if (reply.compare(0, nl, "ok") == 0 && nl == 2) return true;
            why = "err";
            return false;
        }
        const int64_t left = deadline - now_ms();
        if (left <= 0 || reply.size() > 64) { close_text_helper(); why = "timeout"; return false; }   // out of step: start over
        pollfd p{th_out_, POLLIN, 0};
        const int r = poll(&p, 1, static_cast<int>(std::min<int64_t>(left, 100)));
        if (r < 0 && errno != EINTR) { close_text_helper(); why = "helper ended"; return false; }
        if (r <= 0) continue;
        char tmp[64];
        const ssize_t n = read(th_out_, tmp, sizeof tmp);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close_text_helper(); why = "helper ended"; return false; }
        reply.append(tmp, static_cast<size_t>(n));
    }
}

void WindowStreamer::close_text_helper() {
    if (th_in_ >= 0) ::close(th_in_);   // stdin EOF first: the helper restores the pasteboard
    if (th_out_ >= 0) ::close(th_out_);
    th_in_ = th_out_ = -1;
    if (th_pid_ > 0) {
        kill_owned(th_pid_, std::chrono::milliseconds(200));
        untrack(th_pid_);
        th_pid_ = -1;
    }
}

bool WindowStreamer::launch_app(const std::string& app, std::string& err, const std::string& activation_token) {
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
        const GuestWin* front = nullptr;   // its front window on the desktop: takes the token now
        for (const auto& [wid, window] : wins_) {
            if (!(window.bundle == app || window.owner == app ||
                  (app.find('/') != std::string::npos && guest_app_name(app) == window.owner))) continue;
            visible = true;
            if (app_layer(window.layer) && !window.toolbar_popup && window.created && (!front || window.z > front->z)) front = &window;
        }
        if (!visible) pending_launches_[app] = asked_ms = now_ms();
        if (!activation_token.empty() && front) sink_.activate(kIdBase | front->wid, activation_token);
        else if (!activation_token.empty()) launch_tokens_[app] = {activation_token, now_ms()};
    }
    std::string out;
    int rc = quick(cmd, &out, timeout_ms);
    if (rc != 0) {
        { std::lock_guard<std::mutex> lock(mu_); pending_launches_.erase(app); launch_tokens_.erase(app); }
        err = out.empty() ? ("exit " + std::to_string(rc)) : out; return false;
    }
    last_input_ms_.store(now_ms());
    if (app.find('/') == std::string::npos && app.find('.') != std::string::npos) remember_recent(app);
    if (asked_ms) {
        // P5 W4 (L-20): no window 45 s after the request, open it once more. "open" on an app that
        // still runs only activates it, so a slow app is not started twice. The list watcher drops
        // the pending entry when a window shows; a newer request for the app replaces it.
        helper([this, app, asked_ms] {
            while (running_.load() && !should_relaunch(asked_ms, now_ms(), false, 0)) idle(1000);
            bool has_window;
            {
                std::lock_guard<std::mutex> lk(mu_);
                const auto it = pending_launches_.find(app);
                has_window = it == pending_launches_.end() || it->second != asked_ms;
            }
            if (!running_.load() || !should_relaunch(asked_ms, now_ms(), has_window, 0)) return;
            stream_log(root_) << "relaunch " << app << ": no window after 45 s\n";
            quick(gui_open_command(app), nullptr, 30000);
        });
    }
    return true;
}

void WindowStreamer::remember_recent(const std::string& id) {
    std::lock_guard<std::mutex> lk(recent_mu_);
    const fs::path path = fs::path(root_) / "runtime" / "config" / "recent-apps.txt";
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
    if (watching_.load()) helper([this] { mount_share(); });
}

// /home/u/file.txt -> $HOME/Linux/<share>/... when a share covers it (as the WebDAV share
// mounts it); "" otherwise.
std::string WindowStreamer::guest_path_of_host(const std::string& path) const {
    std::function<std::vector<Share>()> list;
    { std::lock_guard<std::mutex> lk(share_mu_); list = share_list_; }
    return list ? share_guest_path(list(), fs::path(path)) : std::string();
}

void WindowStreamer::reveal_windows_drives() {
    mount_share();
    quick("mkdir -p ~/Linux; open ~/Linux", nullptr, 15000);
}

void WindowStreamer::open_dropped_files(uint64_t host_window_id, const std::vector<std::string>& paths) {
    GuestWin g;
    if (lookup(host_window_id, g)) open_files(g.bundle, paths);
}

void WindowStreamer::open_files(const std::string& bundle, const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    bool share_on;
    { std::lock_guard<std::mutex> lk(share_mu_); share_on = share_on_ && !share_url_.empty(); }
    helper([this, bundle, list = paths, share_on] {
        if (share_on) mount_share();
        const auto guarded = share_protected_paths(wsm::core::resolve_wsm_root(), wsm::core::exe_dir(), wsm::core::asset_dir());
        const auto refuse = [&](const char* why) { stream_log(root_) << "drop: refused " << why << "\n"; };   // never the path
        std::string args;
        for (const auto& p : list) {
            const fs::path raw(p);
            if (!raw.is_absolute() || p.size() > 4096 || std::any_of(p.begin(), p.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; })) { refuse("bad path"); continue; }
            if (std::any_of(raw.begin(), raw.end(), [](const fs::path& s) { return s == ".."; })) { refuse("parent segment"); continue; }
            std::error_code ec;
            const fs::path real = fs::canonical(raw, ec);   // realpath: links and "..", resolved
            if (ec) { refuse("not found"); continue; }
            if (path_is_protected(real, guarded)) { refuse("protected"); continue; }
            const bool is_dir = fs::is_directory(real, ec);
            const std::string in_share = share_on ? guest_path_of_host(real.string()) : std::string();
            if (in_share.empty() && !is_dir && !fs::is_regular_file(real, ec)) { refuse("not a regular file"); continue; }
            const auto plan = plan_drop(in_share, real.filename().string(), is_dir);
            if (!plan) { refuse("outside the shares"); continue; }
            if (!plan->copy_name.empty()) {   // not in a share: copy it into the runtime first
                quick("mkdir -p ~/Downloads/WSM", nullptr, 10000);
                if (!copy_to_guest(real.string(), "Downloads/WSM/" + plan->copy_name)) { refuse("copy failed"); continue; }
            }
            args += " " + dq_home(plan->open_path);
        }
        if (!args.empty()) quick(drop_open_command(bundle, args), nullptr, 20000);
    });
}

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

// Runs f with a spawner that tracks every child it starts (stop() signals them), then untracks them.
template <class F> void WindowStreamer::with_tracked_spawn(F&& f) const {
    std::vector<pid_t> mine;
    const GuestSpawn spawn = [&](const std::vector<std::string>& argv, int* o, int* i, bool merge) {
        const pid_t pid = spawn_tracked(argv, o, i, merge);
        if (pid > 0) mine.push_back(pid);
        return pid;
    };
    f(&spawn);
    for (pid_t pid : mine) untrack(pid);
}

void WindowStreamer::mount_share() {
    if (stopping_.load()) return;
    std::string url;
    bool on;
    {
        std::lock_guard<std::mutex> lk(share_mu_);
        url = share_url_;
        on = share_on_;
    }
    // G1: the mount, the home links and the guest setup are guest_link's (quinced runs them headless).
    // Its ssh calls go through the tracked spawner, so stop() ends a stalled mount at once.
    if (const auto g = ssh_()) with_tracked_spawn([&](const GuestSpawn* spawn) { mount_guest_share(root_, *g, url, on, spawn); });
}

// Icons for the "System Apps" folder (Finder, Calculator, ...), rendered inside macOS once and
// unpacked to runtime/apps/icons/system/<bundle id>.png. Without them the folder showed
// letters until each app had been opened once (#141). The tar is read in-process
// (extract_icon_tar): no host tar ever runs on guest bytes.
void WindowStreamer::fetch_system_icons() {
    std::error_code ec;
    const fs::path dir = fs::path(root_) / "runtime" / "apps" / "icons" / "system";
    if (fs::exists(dir / "complete", ec)) return;
    if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-system-icons.sh").string(), "Library/Caches/WSM/wsm-system-icons.sh")) return;
    std::string out;
    if (guest_exec("zsh ~/Library/Caches/WSM/wsm-system-icons.sh ~/Library/Caches/WSM/system-icons.tar", &out, 11 * 60 * 1000) != 0) return;
    // "ICONS <done> <total>" from the guest: from_chars, so an overflowing number is no number.
    int done = 0, total = 0;
    const auto at = out.find("ICONS ");
    if (at == std::string::npos) return;
    const char* p = out.data() + at + 6;
    const char* const end = out.data() + out.size();
    const auto r = std::from_chars(p, end, done);
    if (r.ec != std::errc() || done <= 0) return;
    if (r.ptr < end && *r.ptr == ' ' && (std::from_chars(r.ptr + 1, end, total).ec != std::errc() || total < 0)) total = 0;
    fs::create_directories(dir, ec);
    const fs::path tar = dir / "system-icons.tar";
    if (!copy_icon_tar(tar)) return;   // refused during the copy past kIconTarMax
    std::string bytes;
    {
        std::ifstream f(tar, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    fs::remove(tar, ec);
    if (extract_icon_tar(bytes, dir) < 0) stream_log(root_) << "System icons: the archive from the guest was malformed\n";
    // A few bundles have no identifier; a slow first run that stopped early is retried next start.
    if (total > 0 && done + 3 >= total) std::ofstream(dir / "complete") << done << "\n";
}

bool WindowStreamer::copy_icon_tar(const std::filesystem::path& local, uint64_t max_bytes) {
    const auto g = ssh_();
    if (!g || stopping_.load()) return false;
    bool ok = false;
    with_tracked_spawn([&](const GuestSpawn* spawn) {
        ok = guest_copy_from(*g, "/Users/wsm/Library/Caches/WSM/system-icons.tar", local, max_bytes, 120000, spawn);
    });
    return ok;
}

std::string WindowStreamer::check_app(const std::string& bundle_path) {
    // Opened, but no window came (#155): ask macOS why. "CHECK <reason> <detail>", or empty.
    if (bundle_path.empty() || bundle_path.find('\'') != std::string::npos) return {};
    if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-app-check.sh").string(), "Library/Caches/WSM/wsm-app-check.sh")) return {};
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
    helper([this] {
        if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-sim-tune.sh").string(), "Library/Caches/WSM/wsm-sim-tune.sh")) return;
        for (int round = 0; round < 30; ++round) {
            if (!idle((round ? 30 : 5) * 1000)) return;
            std::string out;
            guest_exec("zsh ~/Library/Caches/WSM/wsm-sim-tune.sh", &out, 120000);
            if (out.find("BOOTING") == std::string::npos) return;
        }
    });
}

void WindowStreamer::prewarm_apps() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(recent_mu_);
        std::ifstream in(fs::path(root_) / "runtime" / "config" / "recent-apps.txt");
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
    helper([this, list] {
        if (!idle(15000)) return;
        wait_for_quiet_guest("prewarm");
        if (!running_.load() || !watching_.load()) return;
        quick("( ( for id in" + list + "; do "
              "p=$(osascript -l JavaScript -e \"ObjC.import('AppKit'); $.NSWorkspace.sharedWorkspace.URLForApplicationWithBundleIdentifier('$id').path.js\" 2>/dev/null); "
              "[[ -n $p && -d \"$p/Contents/MacOS\" ]] && taskpolicy -b find \"$p/Contents/MacOS\" -maxdepth 1 -type f -size -96M -exec cat {} + >/dev/null 2>&1; "
              "done ) </dev/null &>/dev/null & )", nullptr, 15000);
    });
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
        idle(15000);
    }
}

void WindowStreamer::start() {
    std::lock_guard<std::mutex> life(life_mu_);
    if (stopped_ || running_.exchange(true)) return;
    stopping_.store(false);
    std::error_code ec;
    fs::create_directories(fs::path(root_) / "cache" / "tmp", ec);
    fs::create_directories(fs::path(root_) / "logs", ec);
    // The watch session follows the guest link's edges (J6): up starts it, down ends it.
    link_token_ = link_.subscribe([this](bool up) {
        { std::lock_guard<std::mutex> lk(stop_mu_); link_up_ = up; }
        stop_cv_.notify_all();
        if (!up) kick();
    });
    { std::lock_guard<std::mutex> lk(stop_mu_); link_up_ = link_.connected(); }
    auto loop = [this](size_t name, void (WindowStreamer::*fn)()) {
        return std::thread([this, name, fn] {
            pthread_setname_np(pthread_self(), kStreamerThreadNames[name]);   // P5 H1: per-thread CPU in wsmac-bench
            (this->*fn)();
        });
    };
    watch_thread_ = loop(0, &WindowStreamer::watch_loop);
    capture_thread_ = loop(1, &WindowStreamer::capture_loop);
    menubar_thread_ = loop(2, &WindowStreamer::menubar_loop);
    dump_thread_ = loop(3, &WindowStreamer::dump_loop);
    vnc_thread_ = loop(4, &WindowStreamer::vnc_loop);
    input_thread_ = loop(5, &WindowStreamer::input_loop);
    setup_thread_ = loop(6, &WindowStreamer::setup_assistant_loop);
}

void WindowStreamer::stop() {
    std::lock_guard<std::mutex> life(life_mu_);
    stopped_ = true;
    {
        std::lock_guard<std::mutex> lk(stop_mu_);
        running_.store(false);
    }
    {
        std::lock_guard<std::mutex> lk(live_mu_);
        stopping_.store(true);
        for (pid_t pid : live_) detail::signal_owned(pid, SIGTERM);   // guest commands in flight end now
    }
    if (link_token_) { link_.unsubscribe(link_token_); link_token_ = 0; }
    {
        // Interrupt, never close: each loop closes its own fd or reaps its own child after clearing the field.
        std::lock_guard<std::mutex> lock(handle_mu_);
        if (watch_pid_ > 0) detail::signal_owned(watch_pid_, SIGTERM);
        if (const int s = vnc_sock_.load(); s >= 0) shutdown(s, SHUT_RDWR);
    }
    if (const pid_t sh = sh_pid_.load(); sh > 0) detail::signal_owned(sh, SIGTERM);
    stop_cv_.notify_all();
    in_cv_.notify_all();
    cap_cv_.notify_all();
    dump_cv_.notify_all();
    for (std::thread* t : {&vnc_thread_, &watch_thread_, &capture_thread_, &menubar_thread_, &dump_thread_, &input_thread_, &setup_thread_})
        if (t->joinable()) t->join();
    for (;;) {   // helpers may start helpers (request_place, first-connect work): join until none is left
        std::vector<Helper> hs;
        { std::lock_guard<std::mutex> lk(helpers_mu_); hs.swap(helpers_); }
        if (hs.empty()) break;
        for (auto& h : hs) h.thread.join();
    }
    {
        std::lock_guard<std::mutex> lk(text_mu_);
        text_stop_ = true;
    }
    text_cv_.notify_all();
    if (text_thread_.joinable()) text_thread_.join();   // its helper ssh was signalled with the others above
    close_text_helper();
    std::lock_guard<std::mutex> lk(sh_mu_);
    close_shell();
}

std::vector<GuestWin> WindowStreamer::windows() const {
    std::vector<GuestWin> out;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& [wid, g] : wins_) out.push_back(g);
    return out;
}

std::string WindowStreamer::debug_json() const {
    // stats() outside mu_ keeps mu_ short. upsert/destroy do run under mu_ (apply_window_list):
    // that relies on WindowSink's rule that its calls never call back into the streamer.
    // Built with nlohmann: owner and bundle are guest strings (WSMac TD-20).
    nlohmann::json list = nlohmann::json::array();
    for (const auto& g : windows()) {
        const auto st = sink_.stats(kIdBase | g.wid);
        list.push_back({{"wid", g.wid}, {"pid", g.pid}, {"layer", g.layer}, {"z", g.z}, {"x", g.x}, {"y", g.y}, {"w", g.w},
                        {"h", g.h}, {"missing", g.missing}, {"covered", g.covered_rects}, {"owner", g.owner}, {"bundle", g.bundle},
                        {"identity_sent", g.created}, {"presented", st.presented}, {"skipped", st.skipped}, {"host_scale", st.host_scale}});
    }
    return list.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// The last presented frame as a 32-bit top-down BMP (diagnostics).
bool WindowStreamer::debug_dump_frame(uint32_t wid, const std::string& path) {
    std::lock_guard<std::mutex> lk(frame_mu_);
    auto it = last_frames_.find(wid);
    if (it == last_frames_.end() || it->second.px.empty()) return false;
    const Frame& f = it->second;
    uint8_t hdr[54] = {'B', 'M'};
    const auto put = [&](int at, uint32_t v, int n) { for (int i = 0; i < n; ++i) hdr[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put(2, static_cast<uint32_t>(54 + f.px.size()), 4);
    put(10, 54, 4);
    put(14, 40, 4);
    put(18, static_cast<uint32_t>(f.w), 4);
    put(22, static_cast<uint32_t>(-f.h), 4);   // negative: top-down rows
    put(26, 1, 2);
    put(28, 32, 2);
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(hdr), sizeof hdr);
    o.write(reinterpret_cast<const char*>(f.px.data()), static_cast<std::streamsize>(f.px.size()));
    return static_cast<bool>(o);
}

size_t WindowStreamer::window_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return wins_.size() - wins_.count(kMenuBarWid);   // WSMac's menu bar strip is no app window
}

WatchEvent::Kind WindowStreamer::handle_watch_line(std::string_view line) {
    WatchEvent e = parse_watch_line(line);
    switch (e.kind) {
    case WatchEvent::Screen:
        {
            std::lock_guard<std::mutex> lk(mu_);
            screen_w_ = e.w; screen_h_ = e.h;
        }
        if (!watching_.exchange(true)) {
            helper([this] {
                // The first SSH response can arrive before Setup Assistant closes.
                // Avoid prewarming an app or cleaning up while its overlay is active.
                while (running_.load() && (!setup_detection_known_.load() || setup_active_.load())) idle(500);
                if (!running_.load()) return;
                // scp doesn't create folders, and cache cleanup inside macOS can remove it.
                quick("mkdir -p ~/Library/Caches/WSM/icons ~/Library/Caches/WSM/inbox", nullptr, 15000);
                if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-trim.sh").string(), "Library/Caches/WSM/wsm-trim.sh")) return;
                std::string out;
                const int trc = guest_exec("zsh ~/Library/Caches/WSM/wsm-trim.sh", &out, 120000);
                prewarm_apps();
                mount_share();
                // Signed in: a storage move's new location works (its old copy may now be
                // deleted), and a grown disk's space is taken.
                mark_move_proven(root_);
                run_pending_guest_grow(active_vm(root_).vm_dir(), [this](std::string* grow_out) {
                    if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-grow-disk.sh").string(), "Library/Caches/WSM/wsm-grow-disk.sh"))
                        return -1;
                    return guest_exec("sh ~/Library/Caches/WSM/wsm-grow-disk.sh", grow_out, 180000);
                });
                // After the first app launch has had the disk to itself, one
                // after another, each on a quiet guest (P5 W3, L-20): the 17 GB
                // leftover cleanup (from 25 s), then the system icons (from 60 s).
                helper([this, trc] {
                    const int64_t t0 = now_ms();
                    if (!idle(25000)) return;
                    if (trc == 0) {
                        wait_for_quiet_guest("post-setup cleanup");
                        if (running_.load() && watching_.load()) post_setup_cleanup();
                    }
                    while (running_.load() && now_ms() - t0 < 60000) idle(1000);
                    wait_for_quiet_guest("system icons");
                    if (running_.load() && watching_.load()) fetch_system_icons();
                });
            });
        }
        break;
    case WatchEvent::Clipboard:
        if (!clip_on_.load() || !clip_echo_.to_host(e.text)) break;   // off, or our own paste coming back
        sink_.set_clipboard_text(e.text);
        break;
    case WatchEvent::Setup:
        setup_detection_known_.store(true);
        if (e.setup) { if (!setup_active_.exchange(true)) apply_window_list({}, true); }
        else if (setup_active_.exchange(false)) apply_window_list(last_list_, false);
        break;
    case WatchEvent::Windows:
        last_list_ = std::move(e.wins);
        if (!setup_active_ || setup_unhandled_) apply_window_list(last_list_, false);
        break;
    case WatchEvent::Keepalive:
        // Unchanged: apply it again so windows missing from it finish closing.
        if (!setup_active_ || setup_unhandled_) apply_window_list(last_list_, false);
        break;
    case WatchEvent::Disconnect:
        apply_window_list({}, true);
        break;
    case WatchEvent::Bad:
        break;   // never logged: its content is the guest's
    }
    return e.kind;
}

void WindowStreamer::watch_loop() {
    uint32_t recovered_updater = 0;
    while (running_.load()) {
        {
            // No polling: GuestLink's up edge (or a kick) starts a session.
            std::unique_lock<std::mutex> lk(stop_mu_);
            stop_cv_.wait(lk, [&] { return !running_.load() || link_up_; });
        }
        if (!running_.load()) break;
        kick_watch_.store(false);
        // Never connect over SSH, run wsm-trim/prewarm_apps, or mark the guest "watching" while
        // provisioning owns the runtime; doing so competes with UserAccountUpdater on first sign-in
        // and used to trigger wsmd's idle auto-pause right in the middle of 96% setup.
        std::error_code ec;
        if (fs::exists(active_vm(root_).setup_running(), ec) || !fs::exists(active_vm(root_).ready_marker(), ec)) {
            idle(2000);
            continue;
        }
        setup_detection_known_.store(false);
        {
            const WindowGeometry g = instance_profile(active_vm(root_)).geometry;
            std::lock_guard<std::mutex> lk(mu_);
            geometry_ = g;
        }
        std::string desktop;
        if (guest_exec(desktop_probe_command(), &desktop, 15000) != 0) { idle(2000); continue; }
        if (desktop.rfind("UAU ", 0) == 0) {
            std::istringstream probe(desktop.substr(4));
            uint32_t pid = 0; std::string elapsed;
            if (probe >> pid >> elapsed; pid && account_recovery_due(desktop_elapsed_seconds(elapsed)) && recovered_updater != pid) {
                recovered_updater = pid;
                stream_log(root_)
                    << "Recovering stalled runtime UserAccountUpdater pid " << pid << ", age " << elapsed << "\n";
                guest_exec(recover_runtime_account_command(pid), nullptr, 15000);
            }
            idle(2000); continue;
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
                idle(20000);
            }
            idle(2000); continue;
        }
        if (desktop != "READY\n" && desktop != "READY\r\n") { idle(2000); continue; }
        // SSH can answer during boot, before a GUI session exists. AppKit calls
        // can block indefinitely there; wait for this runtime user's console.
        const auto g = ssh_();
        const auto argv = g ? detail::guest_argv(*g, "test \"$(stat -f %Su /dev/console)\" = wsm && exec osascript -l JavaScript -", false)
                            : std::nullopt;
        int in_fd = -1, out_fd = -1;
        pid_t pid = -1;
        {
            std::lock_guard<std::mutex> lock(handle_mu_);   // kick() and stop() see the pid from its start
            if (argv && running_.load()) pid = spawn_(*argv, &out_fd, &in_fd, false);
            watch_pid_ = pid;
        }
        if (pid <= 0) { idle(2000); continue; }
        const auto cfg = load_wsmac_config(wsmac_config_path());   // quietWatcher; textInput: skip Quince's own typed text
        // Review N1: the same flag as key routing too, so typed text never reaches GNOME after a config change.
        write_all(in_fd, window_script(cfg.experimental.quiet_watcher, cfg.experimental.text_input || text_input_.load()));
        ::close(in_fd);

        std::string acc;
        int64_t last_output = now_ms(); bool received_output = false;
        while (running_.load()) {
            pollfd p{out_fd, POLLIN, 0};
            const int r = poll(&p, 1, 100);
            if (r < 0 && errno != EINTR) break;
            if (r <= 0) {
                if (window_watcher_timed_out(now_ms() - last_output, received_output)) {
                    stream_log(root_) << "Window reporter stopped responding; reconnecting without restarting macOS\n";
                    break;
                }
                continue;
            }
            char buf[8192];
            const ssize_t n = read(out_fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            last_output = now_ms();
            acc.append(buf, static_cast<size_t>(n));
            size_t start = 0, pos;
            while ((pos = acc.find('\n', start)) != std::string::npos) {
                std::string_view line(acc.data() + start, pos - start);
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                // Screen dimensions arrive before AppKit finishes its cold
                // start. Tight heartbeat deadlines apply only to the reporter
                // loop, not the initial framework loading on a hard disk.
                const auto kind = handle_watch_line(line);
                if (kind == WatchEvent::Keepalive || kind == WatchEvent::Windows) received_output = true;
                start = pos + 1;
            }
            acc.erase(0, start);
            if (acc.size() > kClipLineMax) acc.clear();   // no newline within any line cap: not a reporter line
        }
        watching_.store(false);
        setup_detection_known_.store(false);
        setup_active_.store(false);
        setup_needs_attention_.store(false);
        { std::lock_guard<std::mutex> lock(handle_mu_); watch_pid_ = -1; }
        kill_owned(pid, std::chrono::milliseconds(200));
        ::close(out_fd);
        // Runtime gone (paused/stopped/booting): drop its windows, retry shortly.
        apply_window_list({}, true);  // disconnected: drop windows, quit nothing
        std::unique_lock<std::mutex> lk(stop_mu_);
        stop_cv_.wait_for(lk, std::chrono::seconds(3), [&] { return !running_.load() || kick_watch_.exchange(false); });
    }
}

void WindowStreamer::setup_assistant_loop() {
    SetupAssistantStep previous = SetupAssistantStep::Unknown;
    int matching_frames = 0;
    int64_t unknown_since = 0;
    const std::string dir = runtime_socket_dir(root_);
    const std::string ppm = dir.empty() ? std::string() : dir + "/wsm-setup.ppm";
    wsm::core::QmpUnixClient q(active_vm(root_).qmp_sock().string());
    std::vector<uint8_t> pixels;
    while (running_.load()) {
        if (!watching_ || !setup_active_) {
            previous = SetupAssistantStep::Unknown; matching_frames = 0; unknown_since = 0;
            setup_needs_attention_.store(false); setup_unhandled_.store(false); idle(500); continue;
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
        int w = 0, h = 0;
        if (ppm.empty() || !prepare_private_file(ppm) || !q.capture_screendump_ppm(ppm, error) || !read_ppm(ppm, 160, 90, pixels, w, h)) {
            matching_frames = 0; idle(1000); continue;
        }
        // The templates are Tahoe's screens: on another macOS every screen counts as unknown (V2).
        const MacosProfile* profile = macos_profile(recorded_macos(active_vm(root_)).value_or("tahoe"));
        const bool templates = profile && profile->setup_assistant_templates;
        const auto action = templates ? recognize_setup_assistant(pixels.data(), w, h) : SetupAssistantAction{};
        // The initial country screen is a detection marker, never an actionable button.
        // Apple Account is safe to handle: its template click is specifically "Other Sign-In
        // Options". The following AccountMenu template clicks only "Set Up Later". No
        // credential field or Continue button is ever guessed or submitted.
        if (!setup_action_clickable(action.step)) {
            previous = action.step; matching_frames = 0;
            idle(1000); continue;
        }
        unknown_since = 0; setup_needs_attention_.store(false); setup_unhandled_.store(false);
        matching_frames = action.step == previous ? matching_frames + 1 : 1;
        previous = action.step;
        if (matching_frames >= 2 && setup_active_.load() && watching_.load()) {
            // Only these exact setup screens are handled. Unknown screens, including legal or
            // account-specific prompts, are left untouched; never guess at a blue button.
            q.send_mouse_click(action.x, action.y);
            previous = SetupAssistantStep::Unknown; matching_frames = 0;
            idle(2500);
        } else idle(1000);
    }
}

namespace {
// reims-util downloading an installer: its process name in /proc.
bool reims_util_running() {
    DIR* d = opendir("/proc");
    if (!d) return false;
    bool found = false;
    while (dirent* e = readdir(d)) {
        if (!std::isdigit(static_cast<unsigned char>(e->d_name[0]))) continue;
        std::ifstream comm(std::string("/proc/") + e->d_name + "/comm");
        std::string name;
        if (std::getline(comm, name) && name == "reims-util") { found = true; break; }
    }
    closedir(d);
    return found;
}
} // namespace

void WindowStreamer::post_setup_cleanup() {
    std::error_code ec;
    const fs::path cfg = active_vm(root_).config_dir();
    if (!fs::exists(active_vm(root_).ready_marker(), ec) || fs::exists(cfg / "setup-cleaned", ec)) return;
    // Confirmed working: we got here because macOS booted, logged in, answers over SSH and its
    // window watcher runs. Inside macOS: the installer's own 17 GB copy ("Previous Content").
    std::string out;
    if (!copy_to_guest((wsm::core::asset_dir() / "guest" / "agent" / "wsm-shrink.sh").string(), "Library/Caches/WSM/wsm-shrink.sh") ||
        guest_exec("taskpolicy -b zsh ~/Library/Caches/WSM/wsm-shrink.sh --leftovers-only", &out, 15 * 60 * 1000) != 0)
        return;  // try again next start
    // On the host: the downloaded installer / recovery images. Only finished ones: a .part is a
    // download in progress (deleting it killed one), and nothing while a download holds the lock.
    uint64_t freed = 0;
    const fs::path inst = fs::path(root_) / "runtime" / "reims-ctl" / "installers";
    {
        // shortcut: assumes the downloader flock()s installers/.lock; the /proc check below covers it otherwise.
        const int lk = ::open((inst / ".lock").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (lk >= 0) {
            int r;
            while ((r = flock(lk, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR) {}
            const bool held = r != 0;
            ::close(lk);
            if (held) return;   // try again next start
        }
        if (reims_util_running()) return;   // try again next start
    }
    for (auto& e : fs::directory_iterator(inst, ec)) {
        auto ext = e.path().extension().string();
        for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (!e.is_regular_file(ec) || e.is_symlink(ec) || (ext != ".img" && ext != ".dmg" && ext != ".pkg")) continue;
        uint64_t sz = e.file_size(ec);
        if (fs::remove(e.path(), ec)) freed += sz;
    }
    std::ofstream(cfg / "setup-cleaned") << "installer images removed: " << (freed >> 20) << " MB\n" << out;
    // The disk image only gives the freed space back when it's rewritten offline; quinced does
    // that the next time the runtime is idle.
    std::ofstream(cfg / "compact-pending") << "after setup\n";
}

void WindowStreamer::apply_window_list(const std::vector<GuestWinInfo>& list, bool disconnected) {
    std::map<uint32_t, GuestWin> seen;
    for (const GuestWinInfo& w : list) {   // parse_watch_line checked every field
        GuestWin g;
        g.wid = w.wid; g.pid = w.pid; g.layer = w.layer;
        g.x = w.x; g.y = w.y; g.w = w.w; g.h = w.h;
        g.owner = w.owner; g.bundle = w.bundle;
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
        if (sig != stack_sig_ && !disconnected) { stack_sig_ = sig; stack_changed_ms_.store(now_ms()); }
    }
    // Windows behaviour: closing an app's last window quits the app. Only apps that had a
    // window streamed (so a launching app with no window yet is left alone), after a short grace.
    {
        std::map<uint32_t, int> now_count;
        for (auto& [wid, g] : seen) if (app_layer(g.layer)) now_count[g.pid]++;
        int64_t t = now_ms();
        for (auto& [wid, g] : wins_) {
            if (!app_layer(g.layer) || g.owner == "Finder" || g.bundle == "com.apple.finder" ||
                now_count.count(g.pid) || disconnected) continue;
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
                helper([this, pid, bundle = quit_bundle_[pid]] { request_quit(pid, bundle); });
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
    for (auto& [wid, g] : wins_) {
        if (wid == kMenuBarWid) continue;     // WSMac's own menu bar strip
        if (seen.count(wid)) { g.missing = 0; continue; }
        if (disconnected || ++g.missing >= 3) gone.push_back(wid);
    }
    for (uint32_t wid : gone) {
        sink_.destroy(kIdBase | wid);
        wins_.erase(wid);
    }
    // A launch with an activation token (L4): the app's first window takes it, once.
    std::set<uint32_t> token_used;
    auto take_token = [&](GuestWin& g) {
        if (!g.created || !app_layer(g.layer) || g.bundle.empty()) return;
        const auto t = launch_tokens_.find(g.bundle);
        if (t == launch_tokens_.end()) return;
        // Unused for 60 s (the launch showed no window): stale, GNOME would refuse it anyway.
        if (now_ms() - t->second.second > 60000) { launch_tokens_.erase(t); return; }
        sink_.activate(kIdBase | g.wid, t->second.first);
        launch_tokens_.erase(t);
        token_used.insert(g.wid);
    };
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
            take_token(wins_[wid]);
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
                take_token(g);
            }
        }
    }
    // Guest to host: macOS brought another of our windows to the front while one of ours has
    // focus (a new document window, a raise from the Dock): we ask GNOME to focus it with our own
    // xdg_activation token. A window just activated with its launch token is left to that.
    const GuestWin* front = nullptr;
    for (const auto& [wid, w] : wins_)
        if (seen.count(wid) && app_layer(w.layer) && !w.toolbar_popup && w.created && (!front || w.z > front->z)) front = &w;
    const uint32_t front_wid = front ? front->wid : 0;
    if (front_wid != front_wid_ && !disconnected) {
        front_wid_ = front_wid;
        const uint64_t fid = focused_host_id_.load();
        // Not right after the user focused a window here: the guest may still show the raise it
        // skipped (focus_guest_window throttles one per pid per 300 ms), and focus would bounce back.
        if (front_wid && fid && fid != (kIdBase | front_wid) && !token_used.count(front_wid) && now_ms() - host_focus_ms_.load() > 500)
            sink_.activate(kIdBase | front_wid, "");
    }
    if (!disconnected) leave_native_fullscreen();
}


// Caller holds mu_. App-layer windows are toplevels with the app's id and name (L-331: the
// owner, not the window's own title); a modal panel (layer 8) names its app's front window as
// parent. Menus and popovers are popups of popup_parent at their offset from it, and are not
// shown without one. The menu bar (menubar_loop) is a popup above its window; its menus hang
// from it, and neither shows while the bar is hidden (L-334).
void WindowStreamer::sync_host_window(GuestWin& g) {
    // Wayland gives clients no global position: the offset only keeps moves and fits consistent.
    pid_offset_.emplace(g.pid, std::make_pair(0, 0));
    desktop::WinDesc d;
    d.id = kIdBase | g.wid;
    d.w_pt = g.w;
    d.h_pt = g.h;
    d.app_id = app_id_for(g.bundle);
    d.title = g.owner.empty() ? g.bundle : g.owner;
    if (g.wid == kMenuBarWid || g.menubar_child) {
        const auto bar = wins_.find(kMenuBarWid);
        if (bar == wins_.end() || !menubar_parent_) return;
        d.popup = true;
        if (g.wid == kMenuBarWid) {
            d.parent = kIdBase | menubar_parent_;
            d.above_parent = true;
            d.title = "Menu bar";
        } else {
            d.parent = kIdBase | kMenuBarWid;
            d.x_pt = g.x - bar->second.x;
            d.y_pt = g.y - bar->second.y;
        }
    } else if (!app_layer(g.layer)) {
        const uint64_t fid = focused_host_id_.load();
        const uint32_t pw = popup_parent(g.pid, fid & kIdBase ? static_cast<uint32_t>(fid) : 0, wins_);
        if (!pw) return;
        const GuestWin& parent = wins_.at(pw);
        d.popup = true;
        d.parent = kIdBase | pw;
        d.x_pt = g.x - parent.x;
        d.y_pt = g.y - parent.y;
    } else if (g.layer == 8) {
        const GuestWin* front = nullptr;
        for (const auto& [wid, w] : wins_)
            if (w.pid == g.pid && w.layer == 0 && !w.toolbar_popup && w.created && (!front || w.z > front->z)) front = &w;
        if (front) d.parent = kIdBase | front->wid;
    }
    // The host makes a popup again under a new parent (WaylandHost::upsert): its pixels must come again.
    if (d.popup && g.created && g.host_parent != d.parent) repaint_.insert(g.wid);
    g.host_parent = d.parent;
    sink_.upsert(d);
    g.created = true;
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
        helper([this, bundle = g.bundle] { quick(gui_open_command(bundle), nullptr, 15000); });
    }
    return false;
}


namespace {

// Whole reads and writes; false on EOF, error or the SO_RCVTIMEO timeout (errno EAGAIN).
bool sock_read(int s, void* buf, size_t len) {
    auto* p = static_cast<char*>(buf);
    while (len) {
        const ssize_t n = recv(s, p, len > (1 << 20) ? (1 << 20) : len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n == 0) errno = ECONNRESET; return false; }
        p += n; len -= static_cast<size_t>(n);
    }
    return true;
}
bool sock_write(int s, const void* buf, size_t len) {
    auto* p = static_cast<const char*>(buf);
    while (len) {
        const ssize_t n = send(s, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n; len -= static_cast<size_t>(n);
    }
    return true;
}
// Drops n bytes the stream holds (a reply we never use), without allocating n.
bool sock_skip(int s, size_t n) {
    char tmp[4096];
    while (n) {
        const size_t k = std::min(n, sizeof tmp);
        if (!sock_read(s, tmp, k)) return false;
        n -= k;
    }
    return true;
}
uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
constexpr int kMaxFb = 8192;   // framebuffer side cap: 8192 x 8192 x 4 = 256 MiB at most

} // namespace

// Frames from QEMU's VNC server on vnc.sock in the private runtime socket directory (the runtime
// is started with -vnc unix:, see wsmac_qemu_extra_args). QEMU tracks which parts of the
// screen changed and sends only those, so a blinking caret costs a few hundred bytes instead
// of a 6 MB screen capture. Pixels land straight in fb_ (BGRX).
void WindowStreamer::vnc_loop() {
    const std::string dir = runtime_socket_dir(root_);
    const std::string vnc_path = dir.empty() ? std::string() : dir + "/vnc.sock";
    while (running_.load()) {
        if (!watching_.load()) { vnc_live_.store(false); idle(500); continue; }
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const bool fits = !vnc_path.empty() && unix_socket_path_fits(vnc_path);
        if (fits) std::memcpy(a.sun_path, vnc_path.c_str(), vnc_path.size() + 1);
        // SOCK_CLOEXEC: no ssh child keeps the VNC connection after this loop closes it.
        const int s = fits ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
        int rc = -1;
        if (s >= 0) while ((rc = connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a)) != 0 && errno == EINTR) {}
        if (s < 0 || rc != 0) {
            if (s >= 0) ::close(s);
            vnc_live_.store(false);
            idle(3000);
            continue;
        }
        int rcv = 8 << 20;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
        { std::lock_guard<std::mutex> lock(handle_mu_); vnc_sock_ = s; }
        if (!running_.load()) shutdown(s, SHUT_RDWR);   // stop() ran before the store

        bool ok = true;
        uint8_t b[64];
        // Handshake: RFB 3.8, no authentication (the socket is in the user's own 0700 dir).
        ok = ok && sock_read(s, b, 12) && std::memcmp(b, "RFB ", 4) == 0 && sock_write(s, "RFB 003.008\n", 12);
        uint8_t ntypes = 0;
        ok = ok && sock_read(s, &ntypes, 1) && ntypes > 0 && sock_read(s, b, ntypes);
        uint8_t none = 1;
        ok = ok && sock_write(s, &none, 1) && sock_read(s, b, 4) && be32(b) == 0;
        uint8_t shared = 1;
        ok = ok && sock_write(s, &shared, 1) && sock_read(s, b, 24);
        int w = ok ? be16(b) : 0, h = ok ? be16(b + 2) : 0;
        const uint32_t name_len = ok ? be32(b + 20) : 0;
        ok = ok && w > 0 && h > 0 && w <= kMaxFb && h <= kMaxFb && name_len <= 4096 && sock_skip(s, name_len);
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
        timeval rto{3, 0};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rto, sizeof rto);
        while (ok && running_.load()) {
            uint8_t type = 0;
            if (!watching_.load()) break;
            if (!sock_read(s, &type, 1)) {
                if ((errno == EAGAIN || errno == EWOULDBLOCK) && watching_.load()) continue;  // nothing changed
                break;
            }
            if (type == 0) {                                   // FramebufferUpdate
                if (!sock_read(s, b, 3)) break;
                int n = be16(b + 1);
                for (int i = 0; i < n && ok; ++i) {
                    if (!sock_read(s, b, 12)) { ok = false; break; }
                    int rx = be16(b), ry = be16(b + 2), rw = be16(b + 4), rh = be16(b + 6);
                    int32_t enc = static_cast<int32_t>(be32(b + 8));
                    if (enc == 0) {
                        if (rw <= 0 || rh <= 0 || rx + rw > w || ry + rh > h) { ok = false; break; }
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
                            add_damage(dirty_, {rx, ry, rx + rw, ry + rh});   // each rect, not their box (P5 F2)
                        }
                    } else if (enc == -223) {                  // DesktopSize: the screen was resized
                        if (rw <= 0 || rh <= 0 || rw > kMaxFb || rh > kMaxFb) { ok = false; break; }
                        w = rw; h = rh;
                        std::lock_guard<std::mutex> lk(fb_mu_);
                        fb_w_ = w; fb_h_ = h;
                        fb_.assign(static_cast<size_t>(w) * h * 4, 0);
                        dirty_.assign(1, PixelRect{0, 0, w, h});
                    } else { ok = false; }                     // never asked for anything else
                }
                if (!ok) break;
                cap_kick_.store(true);
                cap_cv_.notify_one();
                ok = request(true);
            } else if (type == 1) {                            // SetColourMapEntries (unused)
                if (!sock_read(s, b, 5) || !sock_skip(s, static_cast<size_t>(be16(b + 3)) * 6)) break;
            } else if (type == 2) {                            // Bell
            } else if (type == 3) {                            // ServerCutText: never used, at most 1 MiB skipped
                if (!sock_read(s, b, 7) || be32(b + 3) > (1u << 20) || !sock_skip(s, be32(b + 3))) break;
            } else break;
        }
        vnc_live_.store(false);
        { std::lock_guard<std::mutex> lock(handle_mu_); vnc_sock_ = -1; }
        ::close(s);
        idle(1000);
    }
}

void WindowStreamer::capture_loop() {
    std::vector<uint8_t> shot, crop;                 // shot: screendump pixels (RGB)
    uint64_t shot_seq = 0;                           // the dump_loop frame in `shot`
    // last_frames_ holds the last presented pixels per window (the diff base). P5 F1: a window's
    // next crop goes into `spare` (the buffer of the frame before), and a presented frame swaps
    // places with last_frames_, so no frame is allocated, zero-filled or copied a second time.
    std::map<uint32_t, std::vector<uint8_t>> spare;
    std::map<uint32_t, std::tuple<int, int, int, int>> prev_geom;
    // What else a crop depends on (P5 F2): the rects other windows cover, and the corner radius.
    std::map<uint32_t, std::pair<std::vector<PixelRect>, double>> prev_look;
    // Per window: pixels known to be its own (taken only while the stack was settled). Covered
    // parts are filled from here, so another app's pixels can never get stuck in a window.
    std::map<uint32_t, std::vector<uint8_t>> clean;
    std::set<uint32_t> redo;                          // shown while unsettled: render again once settled
    int64_t last_full = 0;
    // No frame for this window any more: the next round crops and presents it whole.
    auto forget = [&](uint32_t wid) {
        { std::lock_guard<std::mutex> lk(frame_mu_); last_frames_.erase(wid); }
        prev_geom.erase(wid);
        prev_look.erase(wid);
    };
    while (running_.load()) {
        std::vector<GuestWin> list;
        uint64_t resizing = 0;
        std::set<uint32_t> full;   // in Windows fullscreen: square corners
        std::set<uint32_t> again;  // new host surfaces: present whole (I1)
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& [wid, g] : wins_) list.push_back(g);
            resizing = resize_window_;
            for (auto& [wid, saved] : host_fullscreen_) full.insert(wid);
            again.swap(repaint_);
        }
        for (const uint32_t wid : again) forget(wid);
        auto alive = [&](uint32_t wid) { for (auto& g : list) if (g.wid == wid) return true; return false; };
        const auto prune = [&](auto& m) { for (auto it = m.begin(); it != m.end();) it = alive(it->first) ? std::next(it) : m.erase(it); };
        prune(spare);
        prune(prev_geom);
        prune(prev_look);
        prune(clean);
        const bool settled = now_ms() - stack_changed_ms_.load() > 250;
        const bool dirty_only = dirty_windows_only_.load();   // [experimental] dirtyWindowsOnly (P5 F2)
        {
            std::lock_guard<std::mutex> lk(frame_mu_);
            prune(last_frames_);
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
            const char* v = std::getenv("WSMAC_STREAM_SCREENDUMPS");
            return v && v[0] == '1';
        }();
        const bool vnc = vnc_live_.load() && !(typing && dumps_after_input);
        int bpp = 4;                                  // VNC: B,G,R,X   screendump: R,G,B

        // The frame to crop from: QEMU's VNC framebuffer (only what changed), or a screendump.
        std::unique_lock<std::mutex> fb_lock(fb_mu_, std::defer_lock);
        const uint8_t* src = nullptr;
        int fw = 0, fh = 0;
        std::vector<PixelRect> damage;              // changed area this round (P5 F2: the rects, not their box)
        if (vnc) {
            fb_lock.lock();
            src = fb_.data(); fw = fb_w_; fh = fb_h_;
            damage.swap(dirty_);
            if (fw <= 0 || fh <= 0) { fb_lock.unlock(); idle(50); continue; }
            if (now_ms() - last_full > 2000) { damage.assign(1, PixelRect{0, 0, fw, fh}); last_full = now_ms(); }   // safety net: all windows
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
            damage.assign(1, PixelRect{0, 0, fw, fh});
        }

        int sw, sh;
        { std::lock_guard<std::mutex> lk(mu_); sw = screen_w_; sh = screen_h_; }
        double sx = static_cast<double>(fw) / sw, sy = static_cast<double>(fh) / sh;
        int dy0 = INT_MAX;   // the top changed row
        for (const PixelRect& d : damage) dy0 = std::min(dy0, d.y0);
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
            // An app moving or resizing its own window (a player fitting a new video, a window
            // animating open or to a new size) reports its bounds after the pixels have already
            // moved, frame by frame, so each crop in between held a strip of the macOS desktop
            // at one edge. Keep the last whole frame until the bounds have stopped changing.
            // A resize the user drags on Windows stays live: there the pixels follow the edge.
            const bool user_resizing = resizing == (kIdBase | g.wid);
            // dirtyWindowsOnly: damage taken while a window waits here is gone by the next round, so crop it once it settles (P5 F2).
            if (now_ms() - g.changed_ms < 60 || (!user_resizing && last_frames_.count(g.wid) && now_ms() - g.changed_ms < 250)) {
                if (dirty_only) redo.insert(g.wid);
                continue;
            }
            auto geom = std::make_tuple(px, py, pw, ph);
            const bool geom_changed = prev_geom[g.wid] != geom || !last_frames_.count(g.wid);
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
            const double radius = full.count(g.wid) ? 0.0 : (app_layer(g.layer) ? 24.0 : 8.0) * std::min(sx, sy);
            auto& look = prev_look[g.wid];
            const bool look_changed = look.first != cover || look.second != radius;
            // Nothing changed inside this window (dirtyWindowsOnly: or around it): its last frame is still exact (P5 F2).
            const bool must_redo = settled && redo.count(g.wid);
            if (!crop_window({px, py, px + pw, py + ph}, damage, geom_changed, look_changed, must_redo, dirty_only)) continue;
            if (settled) redo.erase(g.wid); else redo.insert(g.wid);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (auto wi = wins_.find(g.wid); wi != wins_.end()) wi->second.covered_rects = static_cast<int>(cover.size());
            }
            Out o{g.wid, pw, ph, 0, ph - 1, true, {}};
            o.radius = radius;
            o.px.swap(spare[g.wid]);   // P5 F1: reuse a buffer; same size: no allocation, no zero fill
            o.px.resize(static_cast<size_t>(pw) * ph * 4);
            crop_opaque_bgra(o.px.data(), src, fw, bpp, px, py, pw, ph);   // opaque here, so no later alpha pass (P5 F3)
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
            look = {std::move(cover), radius};
            outs.push_back(std::move(o));
        }
        if (fb_lock.owns_lock()) fb_lock.unlock();  // the VNC thread may write again

        for (Out& o : outs) {
            const size_t stride = static_cast<size_t>(o.pw) * 4;
            round_window_pixels(o.px.data(), o.pw, o.ph, o.radius);
            // Only upload the rows that changed since the last frame of this window. Only this
            // thread writes last_frames_, so reading it here needs no lock.
            const auto lf = last_frames_.find(o.wid);
            const bool shown = lf != last_frames_.end();
            o.full = !shown || lf->second.w != o.pw || lf->second.h != o.ph || lf->second.px.size() != o.px.size();
            if (!o.full) {
                const std::vector<uint8_t>& last = lf->second.px;
                while (o.y0 < o.ph && std::memcmp(&last[o.y0 * stride], &o.px[o.y0 * stride], stride) == 0) ++o.y0;
                if (o.y0 == o.ph) { spare[o.wid] = std::move(o.px); continue; }  // unchanged
                while (o.y1 > o.y0 && std::memcmp(&last[o.y1 * stride], &o.px[o.y1 * stride], stride) == 0) --o.y1;
            }
            // Premultiplied BGRA (round_window_pixels); dirty = the changed rows.
            const desktop::Rect dirty = o.full ? desktop::Rect{0, 0, o.pw, o.ph} : desktop::Rect{0, o.y0, o.pw, o.y1 - o.y0 + 1};
            // The frame and its title-bar buttons are known before present() (final review I2): a host event
            // that follows the shown frame (hit_title) finds them. The yellow/green buttons (BGRA) are top left.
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
            // The frame is in last_frames_ before present() (final review I2: hit_title finds the
            // frame being shown). P5 F1: it moves in; the one before becomes the next crop's buffer.
            Frame* fr = nullptr;
            const int before_w = shown ? lf->second.w : 0, before_h = shown ? lf->second.h : 0;
            {
                std::lock_guard<std::mutex> lk(frame_mu_);
                fr = &last_frames_[o.wid];
                fr->w = o.pw; fr->h = o.ph;
                fr->px.swap(o.px);
            }
            // false: not shown yet (no surface, or both buffers busy). Never shown: forget it, so the
            // next round presents it whole even if nothing in it changes. Shown before: the last
            // frame stays the one on screen (the diff base).
            if (!sink_.present(kIdBase | o.wid, o.pw, o.ph, o.pw * 4, fr->px.data(), dirty)) {
                if (!shown) forget(o.wid);
                else {
                    std::lock_guard<std::mutex> lk(frame_mu_);
                    fr->w = before_w; fr->h = before_h;
                    fr->px.swap(o.px);
                }
                spare[o.wid] = std::move(o.px);
                continue;
            }
            spare[o.wid] = std::move(o.px);
            frames_.fetch_add(1);   // P5's latency ends here: the frame is reserved for a commit ("latency_end":"commit")
            if (diag_wait_.exchange(false)) { diag_lat_ms_.store(now_ms() - last_input_ms_.load()); diag_lat_samples_.fetch_add(1); }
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
        std::string e = events_json;
        if (hold_.hold(std::move(e))) return;   // P6 N2b: after the text paste running now
        in_q_.push_back(std::move(e));
    }
    in_cv_.notify_one();
}

void WindowStreamer::push_input(std::string events_json) {
    { std::lock_guard<std::mutex> lk(in_mu_); in_q_.push_back(std::move(events_json)); }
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
    // Its own QMP connection, kept open: every key and click paid a connect and handshake.
    const std::string dir = runtime_socket_dir(root_);
    wsm::core::QmpSession qmp(dir.empty() ? std::string() : dir + "/in.sock", active_vm(root_).qmp_sock().string());
    InputCadence cadence;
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
            if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));   // pacing: a few ms
            std::string resp;
            // QEMU's main loop can stall for a moment (disk I/O on a slow drive, a busy guest):
            // wait longer for the acknowledgement and try again. The rest of the batch is never
            // dropped: it used to be (break), together with the key releases queued in it, so
            // letters went missing and keys stayed down in macOS ("the keyboard is stuck").
            const std::string cmd = "{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[" + events + "]}}";
            bool delivered = qmp.execute(cmd, resp, 3000);
            for (int retry = 0; !delivered && retry < 2 && running_.load(); ++retry) {
                idle(50);
                delivered = qmp.execute(cmd, resp, 3000);
            }
            if (!delivered) {
                stream_log(root_)
                    << "input-send-event not acknowledged after retries: " << resp.substr(0, 200) << "\n";
                continue;   // a key release follows in the queue; nothing is thrown away
            }
            cadence.delivered(events, now_ms());
            if (events.find("\"down\"") != std::string::npos) {
                // Capture after delivery, not before QEMU receives the click/key.
                diag_wait_.store(true); cap_kick_.store(true); cap_cv_.notify_one();
            }
        }
    }
    // Stopping: whatever is still held (keys, buttons) goes up now, behind what is queued, on this
    // connection before it closes. Otherwise Command or Control stays down in the running guest.
    release_held_input(true);
    std::deque<std::string> rest;
    { std::lock_guard<std::mutex> lk(in_mu_); rest.swap(in_q_); }
    for (const auto& events : synchronized_input_batches(rest)) {
        std::string resp;
        if (!qmp.execute("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[" + events + "]}}", resp, 1000))
            stream_log(root_) << "input-send-event not acknowledged at stop: " << resp.substr(0, 200) << "\n";
    }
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
    // (a no-op on Linux: only release_held_input(true) releases; kept so a partial call keeps what is held)
    release_held_input(false, {}, static_cast<int>(ev.button));
    if (!ev.pressed && (suppressed_buttons_.fetch_and(~bit) & bit)) return true;
    if (ev.pressed && ev.button == 0 && app_layer(g.layer)) {
        // The title bar's own actions stay on the desktop; neither press nor release reaches macOS.
        const TitleHit hit = hit_title(ev.window_id, ev.x, ev.y);
        if (hit == TitleHit::Caption || hit == TitleHit::Minimize || hit == TitleHit::Zoom) {
            suppressed_buttons_.fetch_or(bit);
            if (hit == TitleHit::Caption) sink_.move_by_user(ev.window_id);   // the host owns the position
            else if (hit == TitleHit::Minimize) sink_.set_state(ev.window_id, desktop::WinState::Minimized);   // L-330
            else {
                bool maximized;
                { std::lock_guard<std::mutex> lk(mu_); maximized = host_fullscreen_.count(g.wid) > 0; }
                sink_.set_state(ev.window_id, maximized ? desktop::WinState::Normal : desktop::WinState::Maximized);
            }
            return true;
        }
    }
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


// Scroll in wheel notches, Wayland's sign (positive = down, right); the Wayland host already turned
// axis_value120 / axis_discrete into notches and continuous touchpad axes into dy / 15.
bool WindowStreamer::on_scroll(const proto::InputScrollEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return false;
    if (!focus_guest_window(g, true, g.x + ev.x, g.y + ev.y)) return true;
    queue_abs(g.x + ev.x, g.y + ev.y);
    // wheel_steps counts up as positive, as the QEMU wheel buttons do: Wayland's vertical axis is reversed.
    const WheelSteps steps = wheel_steps(wheel_remainder_x_, wheel_remainder_, ev.delta_x, -ev.delta_y);
    // One queued item per wheel message and direction; the input thread merges notches into few HID reports.
    const bool natural = natural_scroll_.load();
    // N1b (experimental): sideways as Shift + vertical wheel (no AC Pan), with a Shift of its own
    // only when none is held already. Off: wheel-left/right as before, which the tablet drops.
    const bool shift_wheel = steps.x != 0 && horizontal_scroll_.load();
    bool add_shift = false;
    if (shift_wheel) {
        std::lock_guard<std::mutex> lk(held_mu_);
        add_shift = !held_keys_.count("shift") && !held_keys_.count("shift_r");
    }
    const auto send = [&](int n, const char* b, bool shifted) {
        if (n == 0) return;
        const std::string shift = "E{\"type\":\"key\",\"data\":{\"down\":%,\"key\":{\"type\":\"qcode\",\"data\":\"shift\"}}}";
        if (shifted) queue_events(std::string(shift).replace(shift.find('%'), 1, "true"));
        std::string events = "W";
        for (int i = 0; i < std::abs(n); ++i) {
            if (i) events += ',';
            events += std::string("{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"") + b +
                      "\"}},{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"" + b + "\"}}";
        }
        queue_events(events);
        if (shifted) queue_events(std::string(shift).replace(shift.find('%'), 1, "false"));
    };
    send(steps.y, wheel_button(true, steps.y, natural), false);
    send(steps.x, shift_wheel ? horizontal_wheel(steps.x, natural).button : wheel_button(false, steps.x, natural), add_shift);
    return true;
}

// Releases in the runtime what it holds but the host no longer does (all = everything held).
// Wayland gives no global key or button state: only the keyboard leave (on_focus_lost, all) and
// the explicit except_* arguments release here; a partial call keeps what is held.
void WindowStreamer::release_held_input(bool all, const std::string& except_key, int except_button) {
    std::vector<std::string> keys;
    std::vector<const char*> buttons;
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        if (all) { keys_.reset(); down_codes_.clear(); text_keys_.reset(); key_qcode_.clear(); }
        for (auto it = held_keys_.begin(); it != held_keys_.end();) {
            if (it->first != except_key && all) {
                keys.push_back(it->first);
                it = held_keys_.erase(it);
            } else {
                ++it;
            }
        }
        const char* names[3] = {"left", "right", "middle"};
        for (int b = 0; b < 3; ++b) {
            if (!(held_buttons_ & (1u << b)) || b == except_button || !all) continue;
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
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        keys_.map = map;
    }
    sink_.inhibit_shortcuts(map.capture_system_keys);   // outside held_mu_: sink calls never wait on us
}

bool WindowStreamer::on_key(const proto::InputKeyEvent& ev, const desktop::KeyInfo& info) {
    if ((ev.window_id & kIdBase) == 0) return false;
    std::vector<QKey> events;   // one key, or a translated shortcut (translateShortcuts)
    std::string q, text;
    {
        std::lock_guard<std::mutex> lk(held_mu_);
        // N2a ([experimental] textInput, with a text sink): a key the US layout cannot type goes as
        // text, and neither its press nor its release reaches macOS as a key. Off: as before.
        std::string over;
        if (text_input_.load() && text_out_) {
            if (!ev.pressed && text_keys_.swallow_up(ev.evdev_code)) return true;
            if (ev.pressed) {
                const KeyRoute r = route_key(ev.evdev_code, info.mods, info.produced, info.dead);
                if (r != KeyRoute::Key) {
                    text_keys_.text_down(ev.evdev_code);
                    if (r == KeyRoute::Swallow) return true;   // a dead key: its character comes as text later
                    text = utf8_of(info.produced);
                } else if (info.mods.ctrl || info.mods.super) {
                    over = shortcut_qcode(info.level1_sym);   // Ctrl+Z on German (the Y key) stays Command+Z
                }
            }
        }
        if (text.empty()) {
            const auto it = key_qcode_.find(ev.evdev_code);
            if (it != key_qcode_.end()) {   // a release goes on the qcode its press used, whatever is held now
                over = it->second;
                if (!ev.pressed) key_qcode_.erase(it);
            } else if (ev.pressed && !over.empty()) {
                key_qcode_[ev.evdev_code] = over;
            }
            q = over.empty() ? map_evdev_to_qcode(keys_.map, ev.evdev_code) : over;
            if (q.empty()) return true;
            if (ev.pressed) down_codes_.insert(ev.evdev_code);
            else down_codes_.erase(ev.evdev_code);
            events = keys_.key(ev.evdev_code, ev.pressed != 0, [this](uint32_t c) { return down_codes_.count(c) > 0; }, over);
            for (const auto& e : events) {
                if (e.down) held_keys_[e.qcode] = e.code;
                else held_keys_.erase(e.qcode);
            }
        }
    }
    if (!text.empty()) {
        if (text_ok(text)) text_out_(ev.window_id, std::move(text));   // security review I1
        return true;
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

void WindowStreamer::bind_input(desktop::HostEvents& h) {
    // Surface-local logical px / ui_scale = guest points. id 0: the pointer left every Mac window.
    h.pointer = [this](uint64_t id, double x, double y) {
        const double k = sink_.ui_scale();
        ptr_win_.store(id);
        ptr_x_.store(static_cast<int>(std::lround(x / k))); ptr_y_.store(static_cast<int>(std::lround(y / k)));
        proto::InputMouseMoveEvent e{}; e.window_id = id; e.x = ptr_x_.load(); e.y = ptr_y_.load();
        on_mouse_move(e);
    };
    h.button = [this](uint64_t id, const char* name, bool down) {
        const std::string n = name;
        proto::InputMouseButtonEvent e{};
        e.window_id = id; e.x = ptr_x_.load(); e.y = ptr_y_.load(); e.pressed = down;
        e.button = n == "left" ? 0 : n == "right" ? 1 : n == "middle" ? 2 : 3;   // side, extra: ignored by on_mouse_button
        on_mouse_button(e);
    };
    h.scroll = [this](uint64_t id, double dx, double dy) {
        proto::InputScrollEvent e{};
        e.window_id = id; e.x = ptr_x_.load(); e.y = ptr_y_.load();
        e.delta_x = static_cast<float>(dx); e.delta_y = static_cast<float>(dy);
        on_scroll(e);
    };
    h.key = [this](uint64_t id, uint32_t code, bool down, const desktop::KeyInfo& info) {
        proto::InputKeyEvent e{};
        e.window_id = id; e.evdev_code = code; e.pressed = down;
        on_key(e, info);
    };
    // N2a: IBus commits and xkb compose results, only with [experimental] textInput on and a text sink.
    h.text = [this](uint64_t id, std::string t) {
        if (text_input_.load() && text_out_ && (id & kIdBase) != 0 && text_ok(t)) text_out_(id, std::move(t));
    };
    h.text_input_on = [this] { return text_input_.load() && text_out_ != nullptr; };
    h.fractional_scale_on = [this] { return fractional_scale_.load(); };   // P6 G2
    // Focus in: the window is raised in macOS (beta.1 focus_guest_window: queued input or a helper,
    // never a wait on the Wayland thread). Focus out: nothing may stay held in macOS.
    h.focus = [this](uint64_t id, bool focused) {
        if (!focused) { on_focus_lost(); return; }
        proto::WindowActionEvent e{};
        e.window_id = id; e.action = static_cast<uint32_t>(proto::WindowActionKind::Focus);
        on_window_action(e);
    };
    // Files from GNOME (paths already parsed by the host). The drop point is not used: macOS opens them in the app.
    h.drop = [this](uint64_t id, std::vector<std::string> paths, double, double) { open_dropped_files(id, paths); };
    // W5/W7: the host selection goes to the guest; Settings > clipboard off stops the host reading it at all.
    h.host_selection = [this](std::string text) { set_guest_clipboard(text); };
    h.clipboard_on = [this] { return clip_on_.load(); };
    h.configure = [this](uint64_t id, int w, int h_px, desktop::WinState st) { on_configure(id, w, h_px, st); };
    // GNOME's close button, Alt+F4, the dock's Quit for the window: its red button (P6 C1).
    h.close = [this](uint64_t id) {
        proto::WindowActionEvent e{};
        e.window_id = id; e.action = static_cast<uint32_t>(proto::WindowActionKind::Close);
        on_window_action(e);
    };
}

void WindowStreamer::debug_key(const std::string& q) {
    for (char c : q) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return;
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
    queue_events("E{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"}}}");
}

// Caller holds mu_. w x h (guest points) for g, kept on the runtime's screen below its menu bar.
// shortcut: a desktop size larger than the guest screen is capped, so a maximized surface can stay
// smaller than GNOME's configure (Mutter accepts it; L-341); a bigger guest screen would fix it.
WindowStreamer::Place WindowStreamer::fit_place(const GuestWin& g, int w, int h) const {
    const int top = menubar_h_ > 0 ? menubar_h_ : 30;
    Place p;
    p.wid = g.wid;
    p.w = std::min(w, screen_w_);
    p.h = std::min(h, screen_h_ - top);
    p.x = std::clamp(g.x, 0, std::max(0, screen_w_ - p.w));
    p.y = std::clamp(g.y, top, std::max(top, screen_h_ - p.h));
    return p;
}

// Maximized and Fullscreen keep the frame from before in host_fullscreen_ (beta.1) and size the Mac
// window to the desktop's size; Normal puts the saved frame back, or takes a tiled size.
void WindowStreamer::on_configure(uint64_t window_id, int w_px, int h_px, desktop::WinState st) {
    GuestWin g;
    if (!lookup(window_id, g) || !app_layer(g.layer) || st == desktop::WinState::Minimized) return;
    const double k = sink_.ui_scale();
    const int w = static_cast<int>(std::lround(w_px / k)), h = static_cast<int>(std::lround(h_px / k));
    if (st == desktop::WinState::Normal) {
        bool saved;
        { std::lock_guard<std::mutex> lk(mu_); saved = host_fullscreen_.count(g.wid) > 0; }
        if (saved) { set_host_fullscreen(g, false); return; }
        // A size GNOME chose (tiling); not one that only echoes a size the guest is still changing.
        if (now_ms() - g.changed_ms < 1000) return;
        proto::WindowActionEvent e{};
        e.window_id = window_id; e.action = static_cast<uint32_t>(proto::WindowActionKind::Resize);
        e.arg1 = w; e.arg2 = h;
        on_window_action(e);
        return;
    }
    if (w < 40 || h < 40) return;
    Place p;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool already = !host_fullscreen_.emplace(g.wid, SavedFrame{g.x, g.y, g.w, g.h}).second;
        p = fit_place(g, w, h);
        if (already && std::abs(p.w - g.w) <= 4 && std::abs(p.h - g.h) <= 4) return;   // a repeated configure
    }
    request_place(p);
}

// Under mu_: every window again (sync_host_window). quinced calls it after a new host connection
// (the windows are made there) and after a Display setting change (WaylandHost::set_ui_scale has
// refreshed the viewports, popup positions and input regions itself, W7).
void WindowStreamer::rescale() {
    std::lock_guard<std::mutex> lk(mu_);
    // Parents first (final review I1): the host drops a popup whose parent it has not made yet, so
    // toplevels, then modal panels, then the menu bar, then menus and popovers (lowest first).
    std::vector<GuestWin*> order;
    for (auto& [wid, g] : wins_) if (g.created) order.push_back(&g);
    const auto rank = [](const GuestWin& g) {
        if (g.wid == kMenuBarWid) return 2;
        if (g.menubar_child || !app_layer(g.layer)) return 3;
        return g.layer == 8 ? 1 : 0;
    };
    std::stable_sort(order.begin(), order.end(), [&](const GuestWin* a, const GuestWin* b) {
        return std::make_pair(rank(*a), a->z) < std::make_pair(rank(*b), b->z);
    });
    for (GuestWin* g : order) {
        sync_host_window(*g);
        repaint_.insert(g->wid);   // a new host has none of their pixels, changed or not
    }
    cap_kick_.store(true);
    cap_cv_.notify_all();
}

// macOS's yellow button minimizes the desktop window (in the runtime it would hide the window in
// the Dock, which nobody can see); green toggles maximized without creating a hidden macOS Space.
// Red goes to the app and closes its window properly. Plain title bar moves the desktop window.
TitleHit WindowStreamer::hit_title(uint64_t window_id, int x, int y) {
    GuestWin g;
    if (!lookup(window_id, g) || !app_layer(g.layer)) return TitleHit::None;
    WindowGeometry geo;
    { std::lock_guard<std::mutex> lk(mu_); geo = geometry_; }
    if (!g.buttons_seen) {   // grey since it opened: either profile layout
        if (const int ht = profile_button_hit(geo, x, y)) return ht == 8 ? TitleHit::Minimize : TitleHit::Zoom;
    }
    bool plain = false;
    if (y >= 0 && y < 52 && x >= geo.close_w - 10) {   // title band; traffic lights excluded
        std::lock_guard<std::mutex> lk(frame_mu_);
        auto it = last_frames_.find(g.wid);
        if (it != last_frames_.end() && x < it->second.w - 8 && y < it->second.h) {
            const Frame& f = it->second;
            // The bar can be grabbed wherever nothing sharp is drawn: plain title bar, Safari's glass
            // toolbar with a gradient behind it, or the title text.
            const uint8_t* c = &f.px[(static_cast<size_t>(y) * f.w + x) * 4];
            auto px_at = [&](int xx, int yy) { return &f.px[(static_cast<size_t>(yy) * f.w + xx) * 4]; };
            auto diff = [](const uint8_t* a, const uint8_t* b) {
                return std::max(std::abs(a[0] - b[0]), std::max(std::abs(a[1] - b[1]), std::abs(a[2] - b[2])));
            };
            // 1. Smooth: no edge between neighbouring pixels (icons, glyphs and outlines have edges).
            plain = caption_is_plain(f.px.data(), f.w, f.h, x, y);
            // 2. The window's title: grey anti-aliased text on mostly plain bar.
            if (!plain) {
                int same = 0, total = 0;
                bool colour = false;
                for (int dy = -5; dy <= 5 && !colour; ++dy) {
                    const int yy = y + dy;
                    if (yy < 0 || yy >= f.h) continue;
                    for (int dx = -7; dx <= 7; ++dx) {
                        const int xx = x + dx;
                        if (xx < 0 || xx >= f.w) continue;
                        const uint8_t* q = px_at(xx, yy);
                        ++total;
                        if (diff(q, c) <= 6) { ++same; continue; }
                        if (std::abs(q[0] - q[1]) > 10 || std::abs(q[1] - q[2]) > 10) { colour = true; break; }
                    }
                }
                plain = !colour && total > 0 && same * 2 >= total;   // mostly bar, at most some text
            }
        }
    }
    return title_hit(x, y, geo, g.min_x, g.min_y, g.zoom_x, g.zoom_y, plain);
}

void WindowStreamer::dump_loop() {
    // Its own QMP connection, kept open (a new one per screendump cost a handshake per frame).
    const std::string dir = runtime_socket_dir(root_);
    wsm::core::QmpSession qmp(dir.empty() ? std::string() : dir + "/cap.sock", active_vm(root_).qmp_sock().string());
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
        if (ppm_path_.empty() || !prepare_private_file(ppm_path_) || !qmp.capture_screendump_ppm(ppm_path_, err)) { idle(300); continue; }
        diag_dump_ms_.store(now_ms() - td);
        int w = 0, h = 0;
        if (!read_ppm(ppm_path_, 1, 1, px, w, h)) { idle(50); continue; }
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


// The app's menu bar (cut from the runtime's own bar, so clicks open the real macOS menus) as a
// popup above the focused app window (L-334). Wayland gives no global pointer position, so the
// space above the window that beta.1 watched becomes the window's own top 8 points (MenuBarHover).
void WindowStreamer::menubar_loop() {
    int64_t last_fit = 0;
    while (idle(40)) {
        if (now_ms() - last_fit > 1000) { last_fit = now_ms(); fit_offscreen_windows(); }
        const uint64_t fid = focused_host_id_.load();
        const uint64_t over = ptr_win_.load();
        const bool in_strip = fid && over == fid && ptr_y_.load() >= 0 && ptr_y_.load() < 8;
        std::lock_guard<std::mutex> lk(mu_);
        const bool shown = wins_.count(kMenuBarWid) > 0;
        auto hide = [&] {
            if (!shown) return;
            sink_.destroy(kIdBase | kMenuBarWid);   // its menus go with it (popups of the bar)
            wins_.erase(kMenuBarWid);
            menubar_pid_ = 0;
            menubar_parent_ = 0;
        };
        const auto it = (fid & kIdBase) ? wins_.find(static_cast<uint32_t>(fid)) : wins_.end();
        if (it == wins_.end() || !app_layer(it->second.layer) || !it->second.created || menubar_h_ <= 0 ||
            menubar_x1_ <= menubar_x0_) { hide(); continue; }
        const GuestWin& g = it->second;
        bool menus_open = false;
        for (const auto& [wid, w] : wins_) menus_open |= w.menubar_child;
        const bool over_bar = over == (kIdBase | kMenuBarWid) || menus_open || now_ms() - menubar_click_ms_.load() < 600;
        if (!menubar_hover_.update(in_strip, over_bar, shown, now_ms())) { hide(); continue; }
        // Show, or follow the focused window / the app's menus.
        const int width = std::min(menubar_x1_ - menubar_x0_, g.w);
        const auto bar = wins_.find(kMenuBarWid);
        if (bar != wins_.end() && menubar_parent_ == g.wid && bar->second.x == menubar_x0_ && bar->second.w == width &&
            bar->second.h == menubar_h_) continue;
        menubar_pid_ = g.pid;
        menubar_parent_ = g.wid;
        GuestWin& b = wins_[kMenuBarWid];
        b.wid = kMenuBarWid; b.pid = g.pid; b.layer = 25; b.owner = g.owner; b.bundle = g.bundle;
        b.x = menubar_x0_; b.y = 0; b.w = width; b.h = menubar_h_;
        b.z = 1 << 30;                    // in front of everything in the runtime, like the real bar
        b.changed_ms = 0; b.last_hash = 0;
        sync_host_window(b);              // a new parent re-creates the popup, and its menus with it
        for (auto& [wid, w] : wins_) if (w.menubar_child) sync_host_window(w);
    }
}

bool WindowStreamer::on_window_action(const proto::WindowActionEvent& ev) {
    GuestWin g;
    if (!lookup(ev.window_id, g)) return (ev.window_id & kIdBase) != 0;
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Focus)) {
        release_held_input(false);   // no-op on Linux (see on_mouse_button)
        if (app_layer(g.layer)) { focused_host_id_.store(ev.window_id); host_focus_ms_.store(now_ms()); }
    }
    if (ev.action == static_cast<uint32_t>(proto::WindowActionKind::Focus) && app_layer(g.layer) && !g.bundle.empty()) {
        // A real pointer press can focus naturally; injecting another click first
        // would turn an ordinary title-bar click into a double-click.
        bool pressed;   // no global button state on Wayland: the buttons the guest holds from us
        { std::lock_guard<std::mutex> lk(held_mu_); pressed = (held_buttons_ & 3u) != 0; }
        if (!pressed) focus_guest_window(g);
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
        Place p;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (resize_window_ || now_ms() - resize_end_ms_ < 1000 || host_fullscreen_.count(g.wid)) return true;
            if (std::abs(ev.arg1 - g.w) <= 4 && std::abs(ev.arg2 - g.h) <= 4) return true;
            p = fit_place(g, ev.arg1, ev.arg2);
        }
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
        helper([this, bundle = g.bundle, wid = g.wid, seen = g.buttons_seen, geo, x, y, click] {
            quick(gui_open_command(bundle), nullptr, 15000);
            if (seen) { idle(300); click(x, y); return; }
            // Up to ~500 ms for a frame of the window in front that shows the coloured buttons;
            // then the red button from the measured centre, else the seed spot (as before).
            int cx = x, cy = y;
            for (int waited = 0; waited < 500; waited += 50) {
                idle(50);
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
        });
    }
    return true;
}


// No host origin is kept: Wayland clients have no global position, the compositor places the window.
void WindowStreamer::set_host_fullscreen(const GuestWin& g, bool on) {
    Place p;
    p.wid = g.wid;
    if (on) {
        // Fill the runtime's screen below its menu bar, shown 1:1 on the monitor. Menus and
        // sheets of the app then open where the monitor shows them.
        std::lock_guard<std::mutex> lk(mu_);
        if (host_fullscreen_.count(g.wid)) return;
        host_fullscreen_[g.wid] = {g.x, g.y, g.w, g.h};
        const int top = menubar_h_ > 0 ? menubar_h_ : 30;
        p.x = 0; p.y = top; p.w = screen_w_; p.h = screen_h_ - top;
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = host_fullscreen_.find(g.wid);
        if (it == host_fullscreen_.end()) return;
        const SavedFrame s = it->second;
        host_fullscreen_.erase(it);
        p.x = s.x; p.y = s.y; p.w = s.w; p.h = s.h;
    }
    request_place(p);
}

void WindowStreamer::request_place(const Place& p) {
    if (place_hook_) { place_hook_(p.wid, p.x, p.y, p.w, p.h); return; }
    {
        std::lock_guard<std::mutex> lk(mu_);
        place_req_[p.wid] = p;
        if (place_busy_) return;
        place_busy_ = true;
    }
    const bool started = helper([this] {
        for (;;) {
            // Windows sends a few sizes in a row (Snap animates): act on the last one.
            const bool run = idle(150);
            Place next;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (place_req_.empty() || !run) { place_req_.clear(); place_busy_ = false; return; }
                next = place_req_.begin()->second;
                place_req_.erase(place_req_.begin());
            }
            drag_place(next);
        }
    });
    if (!started) {   // stopping: nothing runs, and a later start() may place again
        std::lock_guard<std::mutex> lk(mu_);
        place_req_.clear();
        place_busy_ = false;
    }
}

void WindowStreamer::drag_place(const Place& p) {
    // No Accessibility permission in the runtime: the window is moved by its title bar and sized
    // by its bottom-right corner with the pointer, as a person would.
    for (int i = 0; i < 40; ++i) {   // the user's own press first (waited for without the lock)
        {
            std::lock_guard<std::mutex> hk(held_mu_);
            if (!held_buttons_) break;
        }
        if (i == 39 || !idle(50)) return;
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
    const int hx = g.x + off.first;
    const int hy = g.y + off.second;
    auto current = [&](GuestWin& out) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = wins_.find(p.wid);
        if (it == wins_.end()) return false;
        out = it->second;
        return true;
    };
    auto wait_for = [&](auto done) {
        for (int i = 0; i < 30; ++i) {
            if (!idle(50)) return false;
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
        idle(80);
        queue_abs(sx, sy);
        idle(60);
        queue_events(down);
        idle(30);
        for (int s = 1; s <= kSteps; ++s) {
            idle(16);
            queue_abs(sx + (ex - sx) * s / kSteps, sy + (ey - sy) * s / kSteps);
        }
        idle(60);
        queue_events(up);
        idle(60);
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
    for (int pass = 0; pass < 2 && running_.load(); ++pass) {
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
        helper([this, id] {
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
                if (!idle(100)) return;   // stopping: no fullscreen request after stop()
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
                if (!idle(100)) return;   // stopping: no fullscreen request after stop()
                GuestWin g;
                if (!lookup(id, g)) return;
                if (g.x != last.x || g.y != last.y || g.w != last.w || g.h != last.h) { last = g; still_since = now_ms(); }
            }
            sink_.set_state(id, desktop::WinState::Fullscreen);   // W4: its configure brings set_host_fullscreen
        });
    }
}

} // namespace wsm::runtime
