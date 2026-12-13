// P3 W2: WindowStreamer on Linux, against a FakeSink and fake VNC and QMP peers (no compositor, no VM).
#include "wsm/guest_link.hpp"
#include "wsm/keychain.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/text_channel.hpp"
#include "wsm/window_streamer.hpp"

#include "support/fake_sink.hpp"

#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace wsm::runtime;
using wsm::desktop::FakeSink;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; ++failures; } \
} while (0)

namespace {

std::string b64(const std::string& in) {
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c; bits += 8;
        while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
    }
    if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

fs::path temp_root(const std::string& tag) {
    const char* t = std::getenv("TMPDIR");
    fs::path p = fs::path(t && *t ? t : ".") / ("quince-ws-" + tag + "-" + std::to_string(getpid()));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

bool has(const std::vector<std::string>& calls, const std::string& prefix) {
    return std::any_of(calls.begin(), calls.end(), [&](const std::string& c) { return c.rfind(prefix, 0) == 0; });
}
size_t count(const std::vector<std::string>& calls, const std::string& line) {
    return static_cast<size_t>(std::count(calls.begin(), calls.end(), line));
}

template <class F> bool wait_until(F f, int ms) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

GuestLink idle_link() {   // never started: no edges, no probes
    return GuestLink([] { return std::optional<GuestSsh>(); }, [](const GuestSsh&) { return 1; });
}

int listen_unix(const std::string& path) {
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
    unlink(path.c_str());
    if (s < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 4) != 0) return -1;
    return s;
}
bool read_n(int fd, void* p, size_t n) {
    auto* c = static_cast<char*>(p);
    while (n) {
        const ssize_t r = read(fd, c, n);
        if (r <= 0) return false;
        c += r; n -= static_cast<size_t>(r);
    }
    return true;
}
bool write_s(int fd, const void* p, size_t n) { return send(fd, p, n, MSG_NOSIGNAL) == static_cast<ssize_t>(n); }

void test_parse_watch_line() {
    auto e = parse_watch_line("S 1440 900");
    CHECK(e.kind == WatchEvent::Screen && e.w == 1440 && e.h == 900);
    CHECK(parse_watch_line("S 0 900").kind == WatchEvent::Bad);
    CHECK(parse_watch_line("S 16385 900").kind == WatchEvent::Bad);

    e = parse_watch_line("W 11|42|0|10|20|640|480|TextEdit|com.apple.TextEdit;12|43|101|-5|0|200|100|Safari|com.apple.Safari");
    CHECK(e.kind == WatchEvent::Windows && e.wins.size() == 2);
    if (e.wins.size() == 2) {
        CHECK(e.wins[0].wid == 11 && e.wins[0].pid == 42 && e.wins[0].layer == 0 && e.wins[0].x == 10 && e.wins[0].y == 20 &&
              e.wins[0].w == 640 && e.wins[0].h == 480 && e.wins[0].owner == "TextEdit" && e.wins[0].bundle == "com.apple.TextEdit");
        CHECK(e.wins[1].wid == 12 && e.wins[1].layer == 101 && e.wins[1].x == -5 && e.wins[1].bundle == "com.apple.Safari");
    }
    e = parse_watch_line("W ");
    CHECK(e.kind == WatchEvent::Windows && e.wins.empty());
    CHECK(parse_watch_line("W").kind == WatchEvent::Windows);

    CHECK(parse_watch_line("K").kind == WatchEvent::Keepalive);
    CHECK(parse_watch_line("\x01").kind == WatchEvent::Disconnect);
    e = parse_watch_line("A 1");
    CHECK(e.kind == WatchEvent::Setup && e.setup);
    e = parse_watch_line("A 0");
    CHECK(e.kind == WatchEvent::Setup && !e.setup);
    CHECK(parse_watch_line("A 2").kind == WatchEvent::Bad);
    CHECK(parse_watch_line("X whatever").kind == WatchEvent::Bad);
    CHECK(parse_watch_line("").kind == WatchEvent::Bad);

    // Caps: entries, sizes, owner, bundle.
    std::string many = "W ";
    for (int i = 0; i < 513; ++i) many += (i ? ";" : "") + std::to_string(i + 1) + "|1|0|0|0|10|10|A|com.a";
    CHECK(parse_watch_line(many).kind == WatchEvent::Bad);
    many.resize(many.rfind(';'));
    CHECK(parse_watch_line(many).wins.size() == 512);
    e = parse_watch_line("W 1|1|0|0|0|0|10|A|com.a;2|1|0|0|0|10|10|B|com.b;3|1|0|0|0|10|16385|C|com.c;4|1|0|-16385|0|10|10|D|com.d;5|x|0|0|0|10|10|E|com.e");
    CHECK(e.kind == WatchEvent::Windows && e.wins.size() == 1 && e.wins[0].wid == 2);
    e = parse_watch_line(std::string("W 1|1|0|0|0|10|10|Evil\nExec=x\x7f|../x"));
    CHECK(e.wins.size() == 1 && e.wins[0].owner == "Evil Exec=x" && e.wins[0].bundle.empty());
    e = parse_watch_line("W 1|1|0|0|0|10|10|" + std::string(400, 'o') + "|com.a");
    CHECK(e.wins.size() == 1 && e.wins[0].owner.size() <= 256);
    CHECK(parse_watch_line("W " + std::string(1 << 20, 'x')).kind == WatchEvent::Bad);   // over the 1 MiB line cap

    // Clipboard.
    e = parse_watch_line("C " + b64("h\xc3\xa9llo"));
    CHECK(e.kind == WatchEvent::Clipboard && e.text == "h\xc3\xa9llo");
    CHECK(parse_watch_line("C " + b64(std::string(kClipboardMax + 1, 'a'))).kind == WatchEvent::Bad);
    CHECK(parse_watch_line("C " + b64(std::string(kClipboardMax, 'a'))).kind == WatchEvent::Clipboard);
    CHECK(parse_watch_line("C " + b64("\xff")).kind == WatchEvent::Bad);
    CHECK(parse_watch_line("C " + b64("\xed\xa0\x80")).kind == WatchEvent::Bad);   // a surrogate
    CHECK(parse_watch_line("C !!!!").kind == WatchEvent::Bad);
    CHECK(parse_watch_line("C =").kind == WatchEvent::Bad);   // empty text
    CHECK(parse_watch_line("C ").kind == WatchEvent::Bad);

    CHECK(sanitize_owner("Evil\nExec=x\x7f") == "Evil Exec=x");
    CHECK(sanitize_owner("a\xff" "b") == "a\xef\xbf\xbd" "b");
    CHECK(sanitize_owner("x\xc2\x85y") == "x y");   // C1 (NEL)
    CHECK(sanitize_owner("  Xcode \t") == "Xcode");
    CHECK(sanitize_owner("evil\xe2\x80\xaegnp.exe\xe2\x80\x8b") == "evilgnp.exe");   // U+202E, U+200B dropped

    CHECK(app_id_for("com.apple.Safari") == "quince.com.apple.Safari");
    CHECK(app_id_for(std::string(201, 'a')) == "quince.unknown");
    CHECK(app_id_for("") == "quince.unknown");
    CHECK(app_id_for("../x") == "quince.unknown");
}

void test_apply_window_list() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("apply");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    const uint64_t id = WindowStreamer::kIdBase | 7;
    ws.handle_watch_line("S 1440 900");
    ws.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit");
    auto calls = sink.calls();
    CHECK(count(calls, "upsert " + std::to_string(id) + " quince.com.apple.TextEdit 640x480") == 1);
    CHECK(sink.desc(id).title == "TextEdit" && !sink.desc(id).popup);
    CHECK(ws.window_count() == 1);

    // The 3-miss grace: gone only after three lists without it.
    ws.handle_watch_line("W ");
    ws.handle_watch_line("K");
    CHECK(!has(sink.calls(), "destroy"));
    ws.handle_watch_line("W ");
    CHECK(count(sink.calls(), "destroy " + std::to_string(id)) == 1);
    CHECK(ws.window_count() == 0);
    ws.handle_watch_line("W ");
    CHECK(count(sink.calls(), "destroy " + std::to_string(id)) == 1);

    // A disconnect drops every window at once.
    sink.clear();
    ws.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit;8|43|0|0|0|300|200|Calculator|com.apple.calculator");
    CHECK(ws.window_count() == 2);
    ws.handle_watch_line("\x01");
    calls = sink.calls();
    CHECK(count(calls, "destroy " + std::to_string(id)) == 1 && count(calls, "destroy " + std::to_string(WindowStreamer::kIdBase | 8)) == 1);
    CHECK(ws.window_count() == 0);

    // A menu (layer 101) is a popup of its app's window; with no window of its app it is not shown.
    sink.clear();
    ws.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit;9|42|101|30|40|100|80|TextEdit|com.apple.TextEdit;10|99|101|0|0|50|50|Other|com.x");
    const auto menu = sink.desc(WindowStreamer::kIdBase | 9);
    CHECK(menu.popup && menu.parent == id && menu.x_pt == 20 && menu.y_pt == 20);
    CHECK(!has(sink.calls(), "upsert " + std::to_string(WindowStreamer::kIdBase | 10)));
    ws.stop();
    fs::remove_all(root);
}

void test_thread_names_and_stats() {
    bool setupgrd = false;
    for (const char* n : kStreamerThreadNames) {
        CHECK(std::strlen(n) <= 15);
        setupgrd |= std::string(n) == "wsmac-setupgrd";
    }
    CHECK(setupgrd);

    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("stats");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.handle_watch_line("S 1440 900");
    ws.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit");
    sink.set_stats(WindowStreamer::kIdBase | 7, {5, 2, 1.25});
    const std::string body = ws.debug_json();
    CHECK(body.find("\"host_scale\":1.25") != std::string::npos);   // P6 G2: /api/stream/windows, additive
    CHECK(body.find("\"presented\":5") != std::string::npos);
    CHECK(body.find("\"skipped\":2") != std::string::npos);
    CHECK(body.find("\"bundle\":\"com.apple.TextEdit\"") != std::string::npos);
    const std::string lat = ws.latency_json();
    CHECK(lat.find("\"input_to_frame_ms\":") != std::string::npos && lat.find("\"input_samples\":") != std::string::npos);
    ws.stop();
    fs::remove_all(root);
}

// No guest line makes the host start anything but ssh or scp to the guest.
void test_guest_triggers_no_host_spawn() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("spawn");
    std::ofstream(root / "known_hosts") << "quince-guest ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIExampleOnlyNotAKey\n";
    GuestSsh g;
    g.ssh_exe = "/usr/bin/ssh";
    g.key = root / "id_ed25519";
    g.known_hosts = root / "known_hosts";
    g.port = 54299;
    const std::string scp = find_ssh_tool("scp", ssh_tool_directories()).string();
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    std::mutex mu;
    std::vector<std::string> argv0;
    ws.set_spawn_for_tests([&](const std::vector<std::string>& argv, int*, int*, bool) -> pid_t {
        std::lock_guard<std::mutex> l(mu);
        argv0.push_back(argv.empty() ? std::string() : argv[0]);
        errno = EIO;
        return -1;
    });
    ws.start();
    std::mt19937 rng(20261211);
    auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const char* bundles[] = {"com.apple.TextEdit", "com.apple.iphonesimulator", "com.apple.finder", "../x", "", "com.apple.Safari"};
    const int layers[] = {0, 3, 8, 19, 25, 101, -1, 600};
    for (int i = 0; i < 1000; ++i) {
        std::string line;
        switch (pick(8)) {
        case 0: line = "S " + std::to_string(800 + pick(1200)) + " " + std::to_string(600 + pick(800)); break;
        case 1: line = std::string("A ") + (pick(4) ? "0" : "1"); break;
        case 2: line = "K"; break;
        case 3: line = "C " + b64("text " + std::to_string(pick(100000)) + "; open -a Calculator; $(xdg-open x)"); break;
        case 4: line = "\x01"; break;
        default: {
            line = "W ";
            const int n = pick(6);
            for (int k = 0; k < n; ++k) {
                if (k) line += ";";
                const bool full = pick(10) == 0;
                line += std::to_string(1 + pick(9)) + "|" + std::to_string(100 + pick(4)) + "|" + std::to_string(layers[pick(8)]) + "|" +
                        (full ? "0|0|1440|900" : std::to_string(pick(1400) - 100) + "|" + std::to_string(pick(900) - 50) + "|" +
                                                     std::to_string(pick(900)) + "|" + std::to_string(pick(700))) +
                        "|Own\x7f" "er " + std::to_string(pick(3)) + "|" + bundles[pick(6)];
            }
        }
        }
        ws.handle_watch_line(line);
    }
    // The first-connect work (mkdir, trim) runs once setup is known to be over.
    ws.handle_watch_line("A 0");
    wait_until([&] { std::lock_guard<std::mutex> l(mu); return !argv0.empty(); }, 3000);
    ws.stop();
    std::lock_guard<std::mutex> l(mu);
    CHECK(!argv0.empty());
    for (const auto& a : argv0) {
        CHECK(a == g.ssh_exe.string() || (!scp.empty() && a == scp));
        if (!(a == g.ssh_exe.string() || a == scp)) std::cerr << "  spawned: " << a << "\n";
    }
    fs::remove_all(root);
}

// F1: QEMU's VNC frames reach the sink cropped to the window; the input queue reaches QMP.
void test_vnc_frames_and_qmp_input() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("vnc");
    const std::string dir = runtime_socket_dir(root.string());
    CHECK(!dir.empty());
    if (dir.empty()) return;
    const int vnc = listen_unix(dir + "/vnc.sock"), qmp = listen_unix(dir + "/in.sock");
    CHECK(vnc >= 0 && qmp >= 0);
    std::atomic<bool> vnc_done{false};
    std::thread vnc_peer([&] {
        const int c = accept4(vnc, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) return;
        uint8_t b[64];
        const int W = 64, H = 48;
        bool ok = write_s(c, "RFB 003.008\n", 12) && read_n(c, b, 12);
        const uint8_t types[2] = {1, 1};
        ok = ok && write_s(c, types, 2) && read_n(c, b, 1);
        const uint8_t zero4[4] = {0, 0, 0, 0};
        ok = ok && write_s(c, zero4, 4) && read_n(c, b, 1);
        uint8_t init[24] = {0, W, 0, H, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0};
        ok = ok && write_s(c, init, 24) && read_n(c, b, 20) && read_n(c, b, 12) && read_n(c, b, 10);
        std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4, 0);
        for (size_t i = 0; i < px.size(); i += 4) { px[i] = 10; px[i + 1] = 20; px[i + 2] = 30; }
        const uint8_t hdr[16] = {0, 0, 0, 1, 0, 0, 0, 0, 0, W, 0, H, 0, 0, 0, 0};
        ok = ok && write_s(c, hdr, 16) && write_s(c, px.data(), px.size());
        while (ok && !vnc_done.load()) {   // further update requests: nothing changed
            pollfd p{c, POLLIN, 0};
            if (poll(&p, 1, 50) > 0 && read(c, b, sizeof b) <= 0) break;
        }
        close(c);
    });
    std::mutex qmu;
    std::vector<std::string> qmp_lines;
    std::thread qmp_peer([&] {
        const int c = accept4(qmp, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) return;
        const char* hello = "{\"QMP\":{\"version\":{}}}\n";
        write_s(c, hello, std::strlen(hello));
        std::string buf;
        char tmp[4096];
        for (;;) {
            const ssize_t n = read(c, tmp, sizeof tmp);
            if (n <= 0) break;
            buf.append(tmp, static_cast<size_t>(n));
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                { std::lock_guard<std::mutex> l(qmu); qmp_lines.push_back(buf.substr(0, nl)); }
                buf.erase(0, nl + 1);
                write_s(c, "{\"return\":{}}\n", 14);
            }
        }
        close(c);
    });

    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.start();
    ws.handle_watch_line("S 64 48");
    ws.handle_watch_line("W 7|42|0|8|8|32|24|TextEdit|com.apple.TextEdit");
    const std::string want = "present " + std::to_string(WindowStreamer::kIdBase | 7) + " 32x24 dirty 0,0,32x24";
    CHECK(wait_until([&] { return has(sink.calls(), want); }, 5000));
    CHECK(ws.vnc_live());
    CHECK(ws.frames_presented() >= 1);

    wsm::proto::InputMouseButtonEvent press{};
    press.window_id = WindowStreamer::kIdBase | 7;
    press.x = 5; press.y = 6; press.button = 0; press.pressed = 1;
    CHECK(ws.on_mouse_button(press));
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> l(qmu);
        return std::any_of(qmp_lines.begin(), qmp_lines.end(), [](const std::string& s) {
            return s.find("input-send-event") != std::string::npos && s.find("\"button\":\"left\"") != std::string::npos;
        });
    }, 5000));

    bool held_at_stop = false;
    // P3 W3: evdev keys through the KeyMapper (pc-style: Ctrl sends Command) and Wayland scroll.
    {
        const auto qmp_has = [&](const std::string& a, const std::string& b = {}) {
            return wait_until([&] {
                std::lock_guard<std::mutex> l(qmu);
                return std::any_of(qmp_lines.begin(), qmp_lines.end(), [&](const std::string& s) {
                    return s.find(a) != std::string::npos && s.find(b) != std::string::npos;
                });
            }, 5000);
        };
        KeyboardMap kb;   // captureSystemKeys: the sink's shortcuts inhibitor follows the setting
        kb.capture_system_keys = true;
        ws.set_keyboard(kb);
        CHECK(has(sink.calls(), "inhibit on"));
        kb.capture_system_keys = false;
        ws.set_keyboard(kb);
        CHECK(has(sink.calls(), "inhibit off"));
        wsm::proto::InputMouseButtonEvent rel = press;
        rel.pressed = 0;
        CHECK(ws.on_mouse_button(rel));
        wsm::proto::InputKeyEvent k{};
        k.window_id = WindowStreamer::kIdBase | 7;
        k.evdev_code = KEY_LEFTCTRL; k.pressed = 1;
        CHECK(ws.on_key(k));
        CHECK(qmp_has("\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"meta_l\""));
        k.evdev_code = KEY_BACK; CHECK(ws.on_key(k));                      // unmapped: swallowed
        k.window_id = 7; k.evdev_code = KEY_C; CHECK(!ws.on_key(k));       // not a Mac window
        k.window_id = WindowStreamer::kIdBase | 7;
        ws.on_focus_lost();                                                 // keyboard leave: Command goes up
        CHECK(qmp_has("\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"meta_l\""));
        {   // the same through the host's events: a key down, then the keyboard leaves the window
            wsm::desktop::HostEvents he;
            ws.bind_input(he);
            he.key(WindowStreamer::kIdBase | 7, KEY_RIGHTCTRL, true, {});
            CHECK(qmp_has("\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"meta_r\""));
            he.focus(WindowStreamer::kIdBase | 7, false);
            CHECK(qmp_has("\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"meta_r\""));
        }
        // Wayland positive y = down; the default (traditional) direction sends wheel-up for it.
        wsm::proto::InputScrollEvent sc{};
        sc.window_id = WindowStreamer::kIdBase | 7; sc.x = 5; sc.y = 6;
        const auto scroll = [&](float dx, float dy) {
            { std::lock_guard<std::mutex> l(qmu); qmp_lines.clear(); }
            sc.delta_x = dx; sc.delta_y = dy;
            return ws.on_scroll(sc);
        };
        CHECK(scroll(0, 2.0f));
        CHECK(qmp_has("\"button\":\"wheel-up\""));
        CHECK(scroll(0, -1.0f));
        CHECK(qmp_has("\"button\":\"wheel-down\""));
        CHECK(scroll(1.0f, 0));
        CHECK(qmp_has("\"button\":\"wheel-right\""));
        ws.set_natural_scroll(true);
        CHECK(scroll(0, -1.0f));
        CHECK(qmp_has("\"button\":\"wheel-up\""));   // natural: the Wayland sign as it comes
        ws.set_natural_scroll(false);
        // N1b ([experimental] horizontalScroll): a horizontal step goes as Shift + the vertical
        // button (the usb-tablet has no AC Pan); off (above), wheel-right as before.
        ws.set_horizontal_scroll(true);
        const auto order = [&](std::vector<std::string> want) {   // each piece in a later QMP line, in order
            return wait_until([&] {
                std::lock_guard<std::mutex> l(qmu);
                size_t at = 0;
                for (const auto& w : want) {
                    while (at < qmp_lines.size() && qmp_lines[at].find(w) == std::string::npos) ++at;
                    if (at++ >= qmp_lines.size()) return false;
                }
                return true;
            }, 5000);
        };
        const std::string shift_down = "\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"shift\"";
        const std::string shift_up = "\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"shift\"";
        CHECK(scroll(1.0f, 0));
        CHECK(order({shift_down, "\"button\":\"wheel-up\"", shift_up}));
        {
            std::lock_guard<std::mutex> l(qmu);
            CHECK(std::none_of(qmp_lines.begin(), qmp_lines.end(), [](const std::string& s) { return s.find("wheel-right") != std::string::npos; }));
        }
        CHECK(scroll(-1.0f, 0));
        CHECK(order({shift_down, "\"button\":\"wheel-down\"", shift_up}));
        wsm::proto::InputKeyEvent sk{};   // Shift already held: no Shift of its own, and it stays down
        sk.window_id = WindowStreamer::kIdBase | 7; sk.evdev_code = KEY_RIGHTSHIFT; sk.pressed = 1;
        CHECK(ws.on_key(sk));
        CHECK(qmp_has("\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"shift_r\""));
        CHECK(scroll(1.0f, 0));
        CHECK(qmp_has("\"button\":\"wheel-up\""));
        {
            std::lock_guard<std::mutex> l(qmu);
            CHECK(std::none_of(qmp_lines.begin(), qmp_lines.end(), [](const std::string& s) { return s.find("\"data\":\"shift") != std::string::npos; }));
        }
        sk.pressed = 0;
        CHECK(ws.on_key(sk));
        ws.set_horizontal_scroll(false);
        // N2a ([experimental] textInput): a German layout's keys through KeyInfo (text_out_ seam; N2b's channel is tested in test_text_channel).
        {
            const auto kq = [](const std::string& q, bool down) {
                return std::string("\"down\":") + (down ? "true" : "false") + ",\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"";
            };
            const auto none = [&](const std::string& q) {
                std::lock_guard<std::mutex> l(qmu);
                return std::none_of(qmp_lines.begin(), qmp_lines.end(), [&](const std::string& s) { return s.find("\"data\":\"" + q + "\"") != std::string::npos; });
            };
            const auto clear = [&] { std::lock_guard<std::mutex> l(qmu); qmp_lines.clear(); };
            std::vector<std::string> texts;   // the test thread calls on_key, so text_out_ runs here
            wsm::proto::InputKeyEvent tk{};
            tk.window_id = WindowStreamer::kIdBase | 7;
            const auto key = [&](uint32_t code, bool down, const wsm::desktop::KeyInfo& info = {}) {
                tk.evdev_code = code; tk.pressed = down;
                return ws.on_key(tk, info);
            };
            const auto flushed = [&] {   // a marker key: everything queued before it has reached QMP
                CHECK(key(KEY_B, true)); CHECK(key(KEY_B, false));
                return qmp_has(kq("b", false));
            };
            wsm::desktop::KeyInfo de_y;   // German: the Y key types z
            de_y.produced = U'z'; de_y.level1_sym = 'z';
            // Off (the default): the positional key, exactly as before.
            clear();
            CHECK(key(KEY_Y, true, de_y) && key(KEY_Y, false, de_y));
            CHECK(qmp_has(kq("y", true)) && qmp_has(kq("y", false)));
            ws.set_text_out(nullptr);
            ws.set_text_input(true);   // on, but no text sink: still the positional key
            clear();
            CHECK(key(KEY_Y, true, de_y) && key(KEY_Y, false, de_y));
            CHECK(qmp_has(kq("y", true)) && qmp_has(kq("y", false)));
            ws.set_text_out([&](uint64_t id, std::string t) { if (id == (WindowStreamer::kIdBase | 7)) texts.push_back(std::move(t)); });
            // text_key_release_swallowed: neither the press nor the release goes as a key; one text "z".
            clear();
            CHECK(key(KEY_Y, true, de_y) && key(KEY_Y, false, de_y));
            CHECK(flushed());
            CHECK(none("y") && none("z"));
            CHECK(texts.size() == 1 && texts[0] == "z");
            // US typing unchanged with the flag on.
            wsm::desktop::KeyInfo us_a; us_a.produced = U'a'; us_a.level1_sym = 'a';
            clear();
            CHECK(key(KEY_A, true, us_a) && key(KEY_A, false, us_a));
            CHECK(qmp_has(kq("a", true)) && qmp_has(kq("a", false)) && texts.size() == 1);
            // shortcut_uses_layout_letter: Ctrl+Y on German is Command+Z (pc-style: Ctrl sends Command), and
            // key_release_always_sent_for_pressed_key: Y's release after Ctrl's still releases z.
            wsm::desktop::KeyInfo ctrl_y = de_y; ctrl_y.produced = U'\x1a'; ctrl_y.mods.ctrl = true;
            clear();
            CHECK(key(KEY_LEFTCTRL, true) && key(KEY_Y, true, ctrl_y) && key(KEY_LEFTCTRL, false) && key(KEY_Y, false, de_y));
            CHECK(flushed());
            CHECK(qmp_has(kq("meta_l", true)) && qmp_has(kq("z", true)) && qmp_has(kq("z", false)) && none("y"));
            CHECK(texts.size() == 1);
            // A dead key (German acute) is swallowed, press and release.
            wsm::desktop::KeyInfo dead; dead.dead = true; dead.level1_sym = 0xfe51;
            clear();
            CHECK(key(KEY_EQUAL, true, dead) && key(KEY_EQUAL, false, dead));
            CHECK(flushed());
            CHECK(none("equal") && texts.size() == 1);
            // HostEvents::text (IBus commits, compose results) goes to the same sink, only with the flag on.
            wsm::desktop::HostEvents ht;
            ws.bind_input(ht);
            CHECK(ht.text_input_on && ht.text_input_on());
            ht.text(WindowStreamer::kIdBase | 7, "\xc3\xa9");
            CHECK(texts.size() == 2 && texts[1] == "\xc3\xa9");
            ws.set_text_input(false);
            CHECK(!ht.text_input_on());
            ht.text(WindowStreamer::kIdBase | 7, "x");
            CHECK(texts.size() == 2);
        }
        // Through the host's pointer, button and scroll events, then hold a key and a button into stop().
        wsm::desktop::HostEvents hp;
        ws.bind_input(hp);
        const uint64_t id7 = WindowStreamer::kIdBase | 7;
        hp.pointer(id7, 5, 6);
        { std::lock_guard<std::mutex> l(qmu); qmp_lines.clear(); }
        hp.scroll(id7, 0, 1.0);
        CHECK(qmp_has("\"button\":\"wheel-up\""));
        hp.button(id7, "extra", true);   // a side button: ignored
        { std::lock_guard<std::mutex> l(qmu); qmp_lines.clear(); }
        hp.button(id7, "left", true);
        hp.key(id7, KEY_LEFTSHIFT, true, {});
        CHECK(qmp_has("\"down\":true,\"button\":\"left\""));
        CHECK(qmp_has("\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"shift\""));
        held_at_stop = true;
    }
    vnc_done = true;
    const auto t0 = std::chrono::steady_clock::now();
    ws.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));   // every thread joined, promptly
    if (held_at_stop) {   // stop() let the held key and button go before the QMP connection closed
        std::lock_guard<std::mutex> l(qmu);
        const auto sent = [&](const std::string& s) {
            return std::any_of(qmp_lines.begin(), qmp_lines.end(), [&](const std::string& x) { return x.find(s) != std::string::npos; });
        };
        CHECK(sent("\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":\"shift\""));
        CHECK(sent("\"down\":false,\"button\":\"left\""));
    }
    shutdown(vnc, SHUT_RDWR); shutdown(qmp, SHUT_RDWR);
    close(vnc); close(qmp);
    vnc_peer.join();
    qmp_peer.join();
    fs::remove_all(root);
}

// The system icons tar from the guest: only <bundle id>.png regular files land on the host.
void test_icon_tar() {
    auto entry = [](const std::string& name, char type, const std::string& data) {
        std::string h(512, '\0');
        std::memcpy(h.data(), name.data(), std::min<size_t>(name.size(), 100));
        std::snprintf(h.data() + 124, 12, "%011o", static_cast<unsigned>(data.size()));
        h[156] = type;
        std::memcpy(h.data() + 257, "ustar", 5);
        std::string out = h + data;
        out.resize((out.size() + 511) / 512 * 512, '\0');
        return out;
    };
    auto chunk = [](const std::string& type, const std::string& data) {
        std::string c;
        for (int s = 24; s >= 0; s -= 8) c += static_cast<char>((data.size() >> s) & 0xFF);
        return c + type + data + std::string(4, '\0');   // CRC not checked
    };
    const std::string ihdr = std::string("\0\0\1\0\0\0\1\0\x08\x06\0\0\0", 13);   // 256 x 256
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", ihdr) + chunk("IDAT", "xx") + chunk("IEND", "");
    const std::string huge = std::string("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", std::string("\0\0\x20\0\0\0\1\0\x08\x06\0\0\0", 13)) + chunk("IEND", "");
    const std::string cut = png.substr(0, png.size() - 5);
    const std::string tar = entry("./", '5', "") + entry("./com.apple.finder.png", '0', png) + entry("../evil.png", '0', png) +
                            entry("./a/../../b.png", '0', png) + entry("./com.apple.Safari.png", '2', "") +
                            entry("./._com.apple.finder.png", '0', png) + entry("./com.apple.notpng.png", '0', "GIF89a") +
                            entry("./com.apple.huge.png", '0', huge) + entry("./com.apple.cut.png", '0', cut) +
                            entry("./PaxHeader", 'x', "30 path=../../x.png\n") + std::string(1024, '\0');
    const auto dir = temp_root("icons");
    CHECK(extract_icon_tar(tar, dir) == 1);
    CHECK(fs::exists(dir / "com.apple.finder.png"));
    size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) { (void)e; ++n; }
    CHECK(n == 1);
    CHECK(extract_icon_tar(tar.substr(0, 700), dir) >= 0);   // truncated: no crash
    fs::remove_all(dir);
}

} // namespace

GuestSsh pinned_ssh(const fs::path& root);

// Important 1: finished helpers are joined; final review I2 (b) and M3: no scheduling bound. Host
// clipboard changes share one paste worker: while it is stuck in ssh, newer texts replace the waiting one.
void test_helpers_bounded() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("helpers");
    const GuestSsh g = pinned_ssh(root);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool open = false;
    std::vector<std::string> pasted;   // one entry per paste ssh started
    ws.set_spawn_for_tests([&](const std::vector<std::string>&, int*, int*, bool) -> pid_t {
        std::unique_lock<std::mutex> l(gate_mu);
        pasted.push_back("spawn");
        gate_cv.wait(l, [&] { return open; });
        return -1;   // the paste fails: nothing to wait for
    });
    ws.handle_watch_line("S 64 48");   // watching: host clipboard changes go to the guest
    ws.set_guest_clipboard("copy 0");
    CHECK(wait_until([&] { std::lock_guard<std::mutex> l(gate_mu); return pasted.size() == 1; }, 3000));
    for (int i = 1; i < 500; ++i) ws.set_guest_clipboard("copy " + std::to_string(i));
    CHECK(ws.helper_count() == 1);   // one worker, held in its first ssh
    { std::lock_guard<std::mutex> l(gate_mu); open = true; }
    gate_cv.notify_all();
    CHECK(wait_until([&] { return ws.helper_count() == 0; }, 3000));
    { std::lock_guard<std::mutex> l(gate_mu); CHECK(pasted.size() == 2); }   // the first text, then only the newest
    std::string err;
    for (int i = 0; i < 200; ++i) ws.launch_app("com.apple.TextEdit", err);   // each a helper that fails fast
    CHECK(wait_until([&] { return ws.helper_count() == 0; }, 5000));          // every one joined
    ws.stop();
    fs::remove_all(root);
}

GuestSsh pinned_ssh(const fs::path& root) {
    std::ofstream(root / "known_hosts") << "quince-guest ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIExampleOnlyNotAKey\n";
    GuestSsh g;
    g.ssh_exe = "/usr/bin/ssh";
    g.key = root / "id_ed25519";
    g.known_hosts = root / "known_hosts";
    g.port = 54299;
    return g;
}

// Important 2: the share mount's ssh is tracked, so stop() ends a stalled one at once.
void test_stalled_mount_stop() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("mount");
    const GuestSsh g = pinned_ssh(root);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    std::atomic<int> spawned{0};
    ws.set_spawn_for_tests([&](const std::vector<std::string>&, int* out, int* in, bool merge) -> pid_t {
        ++spawned;   // a guest that never answers: ssh stand-in that just sleeps
        return wsm::runtime::detail::spawn_ssh({"/usr/bin/sleep", "60"}, out, in, merge);
    });
    ws.handle_watch_line("S 64 48");
    ws.set_share("http://127.0.0.1:1/share", true);
    CHECK(wait_until([&] { return spawned.load() >= 1; }, 3000));
    const auto t0 = std::chrono::steady_clock::now();
    ws.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    const int after = spawned.load();
    ws.mount_share();   // after stop(): no guest command starts
    CHECK(spawned.load() == after);
    fs::remove_all(root);
}

// Important 3: the icon tar copy stops past its cap; nothing is left on disk.
void test_icon_copy_capped() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("iconcap");
    const GuestSsh g = pinned_ssh(root);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    std::atomic<long> bytes{0};
    ws.set_spawn_for_tests([&](const std::vector<std::string>&, int* out, int* in, bool merge) -> pid_t {
        return wsm::runtime::detail::spawn_ssh({"/usr/bin/head", "-c", std::to_string(bytes.load()), "/dev/zero"}, out, in, merge);
    });
    const fs::path local = root / "system-icons.tar";
    bytes = (1 << 20) + 1;
    CHECK(!ws.copy_icon_tar(local, 1 << 20));
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(root)) files += e.path().filename() != "known_hosts";
    CHECK(files == 0);   // no tar, no temp file
    bytes = 4096;
    CHECK(ws.copy_icon_tar(local, 1 << 20));
    CHECK(fs::exists(local) && fs::file_size(local) == 4096);
    CHECK(WindowStreamer::kIconTarMax == 256ull << 20);
    ws.stop();
    fs::remove_all(root);
}

// Review minor 5: QEMU that accepts QMP connections and never answers bounds stop() (~5 s screendump timeout).
void test_stalled_qmp_stop() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("qmpstall");
    const std::string dir = runtime_socket_dir(root.string());
    CHECK(!dir.empty());
    if (dir.empty()) return;
    const int cap = listen_unix(dir + "/cap.sock"), in = listen_unix(dir + "/in.sock");
    CHECK(cap >= 0 && in >= 0);
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.start();
    ws.handle_watch_line("S 64 48");
    ws.handle_watch_line("W 7|42|0|8|8|32|24|TextEdit|com.apple.TextEdit");   // no VNC: the capture loop asks for screendumps
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    const auto t0 = std::chrono::steady_clock::now();
    ws.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(8));
    close(cap); close(in);
    fs::remove_all(root);
}


// ---- P3 W4: window behaviour ----

void test_title_hit_and_rules() {
    const WindowGeometry g;   // Tahoe
    const int close_x = close_button(g, g.btn1_x, g.btn_y).first;
    CHECK(close_x == 26);
    CHECK(title_hit(close_x, g.btn_y, g, 49, 26, 72, 26, false) == TitleHit::Close);
    CHECK(title_hit(49, 26, g, 49, 26, 72, 26, false) == TitleHit::Minimize);
    CHECK(title_hit(72, 26, g, 49, 26, 72, 26, false) == TitleHit::Zoom);
    CHECK(title_hit(300, 8, g, 49, 26, 72, 26, true) == TitleHit::Caption);
    CHECK(title_hit(300, 8, g, 49, 26, 72, 26, false) == TitleHit::None);
    CHECK(title_hit(300, 100, g, 49, 26, 72, 26, true) == TitleHit::None);

    std::map<uint32_t, GuestWin> wins;
    auto add = [&](uint32_t wid, uint32_t pid, int layer, int z) {
        GuestWin w; w.wid = wid; w.pid = pid; w.layer = layer; w.z = z; w.created = true; wins[wid] = w;
    };
    add(1, 7, 0, 0); add(2, 7, 0, 1); add(3, 8, 0, 2); add(4, 7, 101, 3);
    CHECK(popup_parent(7, 1, wins) == 1);   // focused
    CHECK(popup_parent(7, 3, wins) == 2);   // focus on another app: frontmost of pid 7
    CHECK(popup_parent(7, 0, wins) == 2);
    CHECK(popup_parent(9, 1, wins) == 0);   // no window of pid 9
    wins[2].created = false;
    CHECK(popup_parent(7, 0, wins) == 1);

    CHECK(ui_scale_setting(0) == 1.0f);
    CHECK(ui_scale_setting(1.75) == 1.75f && ui_scale_setting(2.5) == 2.5f && ui_scale_setting(1.0) == 1.0f);
    CHECK(!ui_scale_setting(1.1) && !ui_scale_setting(0.75) && !ui_scale_setting(2.75) && !ui_scale_setting(-1));

    MenuBarHover h;   // L-334: 300 ms in the strip shows it; 1 s after leaving both hides it
    CHECK(!h.update(true, false, false, 1000));
    CHECK(!h.update(true, false, false, 1299));
    CHECK(h.update(true, false, false, 1300));
    CHECK(h.update(false, true, true, 1500));     // over the bar
    CHECK(h.update(false, false, true, 2499));
    CHECK(!h.update(false, false, true, 2500));
    CHECK(!h.update(true, false, false, 2600));   // a new visit waits again
}

void test_popups_focus_configure() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("w4pop");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    std::vector<std::string> places;
    ws.set_place_for_tests([&](uint32_t wid, int x, int y, int w, int h) {
        places.push_back(std::to_string(wid) + " " + std::to_string(x) + "," + std::to_string(y) + " " + std::to_string(w) + "x" + std::to_string(h));
    });
    wsm::desktop::HostEvents he;
    ws.bind_input(he);
    const uint64_t a = WindowStreamer::kIdBase | 7, b = WindowStreamer::kIdBase | 8;
    ws.handle_watch_line("S 1440 900");
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");
    CHECK(!has(sink.calls(), "activate"));   // nothing of ours had focus
    he.focus(a, true);                        // host to guest: window 7 is raised in macOS (beta.1)
    // A menu of pid 7 hangs from its focused window, not the frontmost one; pid 99 has no window.
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit;"
                         "9|7|101|130|140|100|80|TextEdit|com.apple.TextEdit;10|99|101|0|0|50|50|Other|com.x");
    const auto menu = sink.desc(WindowStreamer::kIdBase | 9);
    CHECK(menu.popup && menu.parent == a && menu.x_pt == 30 && menu.y_pt == 40);
    CHECK(!has(sink.calls(), "upsert " + std::to_string(WindowStreamer::kIdBase | 10)));
    CHECK(!has(sink.calls(), "activate"));   // 8 was already in front in the last list
    // A modal panel (layer 8) is a toplevel with its app's window as parent.
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit;"
                         "11|7|8|200|200|300|200|TextEdit|com.apple.TextEdit");
    const auto modal = sink.desc(WindowStreamer::kIdBase | 11);
    CHECK(!modal.popup && modal.parent == b);
    // Guest to host: macOS brings 8 to the front while 7 has focus: we ask for focus on 8.
    sink.clear();
    ws.handle_watch_line("W 8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit;7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit");
    CHECK(!has(sink.calls(), "activate"));   // 7 in front: it has focus already
    std::this_thread::sleep_for(std::chrono::milliseconds(550));   // past the 500 ms after the focus-in
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");
    CHECK(count(sink.calls(), "activate " + std::to_string(b) + " ") == 1);
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");
    CHECK(count(sink.calls(), "activate " + std::to_string(b) + " ") == 1);
    // Another app's window coming to the front takes focus too.
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit;"
                         "12|50|0|0|0|300|200|Notes|com.apple.Notes");
    CHECK(count(sink.calls(), "activate " + std::to_string(WindowStreamer::kIdBase | 12) + " ") == 1);
    // Right after the user focused a window here, a guest front change does not take focus back.
    he.focus(a, true);
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;12|50|0|0|0|300|200|Notes|com.apple.Notes;"
                         "8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");
    CHECK(count(sink.calls(), "activate " + std::to_string(b) + " ") == 1);

    // Maximized at ui_scale 2: 1600x1000 surface px are 800x500 guest points; Normal restores.
    sink.scale = 2.0f;
    he.configure(a, 1600, 1000, wsm::desktop::WinState::Maximized);
    CHECK(places.size() == 1 && places[0] == "7 100,100 800x500");
    he.configure(a, 1600, 1000, wsm::desktop::WinState::Normal);
    CHECK(places.size() == 2 && places[1] == "7 100,100 400x300");
    he.configure(a, 0, 0, wsm::desktop::WinState::Normal);   // ours to choose: nothing
    CHECK(places.size() == 2);
    // A size GNOME chose in Normal (tiling) is taken, unless the guest itself just changed the window.
    he.configure(a, 1200, 800, wsm::desktop::WinState::Normal);
    CHECK(places.size() == 3 && places[2] == "7 100,100 600x400");
    ws.handle_watch_line("W 7|7|0|100|100|500|350|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");
    he.configure(a, 1400, 900, wsm::desktop::WinState::Normal);
    CHECK(places.size() == 3);
    ws.handle_watch_line("W 7|7|0|100|100|400|300|TextEdit|com.apple.TextEdit;8|7|0|150|150|400|300|TextEdit|com.apple.TextEdit");

    // A new ui_scale upserts every window again.
    sink.clear();
    ws.rescale();
    CHECK(count(sink.calls(), "upsert " + std::to_string(a) + " quince.com.apple.TextEdit 400x300") == 1);
    CHECK(count(sink.calls(), "upsert " + std::to_string(b) + " quince.com.apple.TextEdit 400x300") == 1);
    ws.stop();
    fs::remove_all(root);
}

// A guest that answers every command with exit 0 and runs none of them: quick()'s shell reads its
// lines; every other ssh records its argv and exits 0.
struct FakeGuest {
    std::mutex mu;
    std::vector<std::string> argv;
    GuestSpawn spawn() {
        return [this](const std::vector<std::string>& a, int* out, int* in, bool merge) -> pid_t {
            std::string all;
            for (const auto& s : a) all += s + " ";
            { std::lock_guard<std::mutex> l(mu); argv.push_back(all); }
            if (all.find("zsh -s") != std::string::npos)
                return wsm::runtime::detail::spawn_ssh({"/bin/sh", "-c", "while IFS= read -r l; do echo \"__WSM_RC__ 0\"; done"}, out, in, merge);
            return wsm::runtime::detail::spawn_ssh({"/bin/true"}, out, in, merge);
        };
    }
    bool ran(const std::string& part) {
        std::lock_guard<std::mutex> l(mu);
        return std::any_of(argv.begin(), argv.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
    }
};

// Passwordless sudo off: quick() sends the password after each command, never at the shell's start,
// and a changed password goes with the next command in the same shell. Switch on: nothing is sent.
void test_quick_sudo_password() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("quickpw");
    GuestSsh g = pinned_ssh(root);
    std::mutex g_mu;
    WindowStreamer ws(sink, root.string(), [&] { std::lock_guard<std::mutex> l(g_mu); return std::optional<GuestSsh>(g); }, link);
    const fs::path lines = root / "shell-stdin";
    std::atomic<int> shells{0};
    std::string spawned;
    ws.set_spawn_for_tests([&](const std::vector<std::string>& a, int* out, int* in, bool merge) -> pid_t {
        ++shells;
        for (const auto& s : a) spawned += s + " ";
        return wsm::runtime::detail::spawn_ssh({"/bin/sh", "-c", "while IFS= read -r l; do printf '%s\\n' \"$l\" >> '" + lines.string() +
            "'; case $l in *__WSM_RC__*) echo '__WSM_RC__ 0';; esac; done"}, out, in, merge);
    });
    const auto slurp = [&] { std::ifstream f(lines); std::stringstream s; s << f.rdbuf(); return s.str(); };
    CHECK(ws.quick("true") == 0);
    CHECK(slurp() == "true 2>&1; echo \"__WSM_RC__ $?\"\n");
    { std::lock_guard<std::mutex> l(g_mu); g.sudo_password = "pw one"; }
    CHECK(ws.quick("sudo -n true # note") == 0);
    { std::lock_guard<std::mutex> l(g_mu); g.sudo_password = "pw two"; }
    CHECK(ws.quick("sudo -n true") == 0);
    const std::string all = slurp();
    CHECK(all.find("\n(IFS= read -r QUINCE_SUDO_PW; ") != std::string::npos);
    CHECK(all.find("sudo -n true # note\n) 2>&1; echo \"__WSM_RC__ $?\"\n#pw one\n") != std::string::npos);
    CHECK(all.find(") 2>&1; echo \"__WSM_RC__ $?\"\n#pw two\n") != std::string::npos);
    CHECK(shells.load() == 1 && spawned.find("QUINCE") == std::string::npos && spawned.find("pw one") == std::string::npos);
    // The exact byte stream through real shells over a pipe, as sshd gives it: a shell that reads one line
    // at a time hands the command the password without its "#"; one that reads ahead runs the line as a
    // comment. Either way the password never shows in the output.
    { std::lock_guard<std::mutex> l(g_mu); g.sudo_password = "pw; three"; }
    CHECK(ws.quick("[ \"$QUINCE_SUDO_PW\" = 'pw; three' ] && echo match") == 0);
    const std::string last = slurp();
    const fs::path stream = root / "stream", seen = root / "seen";
    { std::ofstream(stream, std::ios::binary) << last.substr(last.rfind("(IFS= read -r")); }
    for (const char* shell : {"/bin/sh", "/bin/bash", "/bin/dash", "/usr/bin/dash"}) {
        if (!fs::exists(shell)) continue;
        const std::string cmd = std::string("cat '") + stream.string() + "' | " + shell + " -s > '" + seen.string() + "' 2>&1";
        CHECK(std::system(cmd.c_str()) == 0);
        std::ifstream f(seen);
        std::stringstream s;
        s << f.rdbuf();
        CHECK(s.str().find("__WSM_RC__") != std::string::npos && s.str().find("three") == std::string::npos);
        if (std::string(shell) == "/bin/bash") CHECK(s.str() == "match\n__WSM_RC__ 0\n");
    }
    ws.stop();
    fs::remove_all(root);
}

void test_launch_token() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("w4tok");
    const GuestSsh g = pinned_ssh(root);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    FakeGuest guest;
    ws.set_spawn_for_tests(guest.spawn());
    std::string err;
    CHECK(ws.launch_app("com.apple.TextEdit", err, "tok"));
    ws.handle_watch_line("S 1440 900");
    ws.handle_watch_line("W 5|3|0|0|0|300|200|Notes|com.apple.Notes");
    ws.handle_watch_line("W 5|3|0|0|0|300|200|Notes|com.apple.Notes;7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit");
    ws.handle_watch_line("W 5|3|0|0|0|300|200|Notes|com.apple.Notes;7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit;"
                         "8|42|0|30|40|640|480|TextEdit|com.apple.TextEdit");
    const auto calls = sink.calls();
    CHECK(count(calls, "activate " + std::to_string(WindowStreamer::kIdBase | 7) + " tok") == 1);
    CHECK(std::count_if(calls.begin(), calls.end(), [](const std::string& c) { return c.find(" tok") != std::string::npos; }) == 1);
    ws.stop();
    fs::remove_all(root);
}

// A fake QEMU: VNC of a w x h screen in one plain colour, and QMP recording each input line.
struct FakeScreen {
    int vnc = -1, qmp = -1;
    std::atomic<bool> done{false};
    std::mutex mu;
    std::vector<std::string> lines;
    std::thread vnc_peer, qmp_peer;
    FakeScreen(const std::string& dir, int W, int H) {
        vnc = listen_unix(dir + "/vnc.sock");
        qmp = listen_unix(dir + "/in.sock");
        vnc_peer = std::thread([this, W, H] {
            const int c = accept4(vnc, nullptr, nullptr, SOCK_CLOEXEC);
            if (c < 0) return;
            uint8_t b[64];
            bool ok = write_s(c, "RFB 003.008\n", 12) && read_n(c, b, 12);
            const uint8_t types[2] = {1, 1};
            ok = ok && write_s(c, types, 2) && read_n(c, b, 1);
            const uint8_t zero4[4] = {0, 0, 0, 0};
            ok = ok && write_s(c, zero4, 4) && read_n(c, b, 1);
            uint8_t init[24] = {uint8_t(W >> 8), uint8_t(W), uint8_t(H >> 8), uint8_t(H), 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0};
            ok = ok && write_s(c, init, 24) && read_n(c, b, 20) && read_n(c, b, 12) && read_n(c, b, 10);
            std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4, 0);
            for (size_t i = 0; i < px.size(); i += 4) { px[i] = 200; px[i + 1] = 200; px[i + 2] = 200; }
            const uint8_t hdr[16] = {0, 0, 0, 1, 0, 0, 0, 0, uint8_t(W >> 8), uint8_t(W), uint8_t(H >> 8), uint8_t(H), 0, 0, 0, 0};
            ok = ok && write_s(c, hdr, 16) && write_s(c, px.data(), px.size());
            while (ok && !done.load()) {
                pollfd p{c, POLLIN, 0};
                if (poll(&p, 1, 50) > 0 && read(c, b, sizeof b) <= 0) break;
            }
            close(c);
        });
        qmp_peer = std::thread([this] {
            const int c = accept4(qmp, nullptr, nullptr, SOCK_CLOEXEC);
            if (c < 0) return;
            const char* hello = "{\"QMP\":{\"version\":{}}}\n";
            write_s(c, hello, std::strlen(hello));
            std::string buf;
            char tmp[4096];
            for (;;) {
                const ssize_t n = read(c, tmp, sizeof tmp);
                if (n <= 0) break;
                buf.append(tmp, static_cast<size_t>(n));
                size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    { std::lock_guard<std::mutex> l(mu); lines.push_back(buf.substr(0, nl)); }
                    buf.erase(0, nl + 1);
                    write_s(c, "{\"return\":{}}\n", 14);
                }
            }
            close(c);
        });
    }
    ~FakeScreen() {
        done = true;
        shutdown(vnc, SHUT_RDWR); shutdown(qmp, SHUT_RDWR);
        close(vnc); close(qmp);
        vnc_peer.join(); qmp_peer.join();
    }
    void clear() { std::lock_guard<std::mutex> l(mu); lines.clear(); }
    bool sent(const std::string& part, int ms = 3000) {
        return wait_until([&] {
            std::lock_guard<std::mutex> l(mu);
            return std::any_of(lines.begin(), lines.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
        }, ms);
    }
};

std::string abs_x(int gx, int sw) { return "\"axis\":\"x\",\"value\":" + std::to_string(static_cast<long>(gx) * 32767 / (sw - 1)) + "}"; }
std::string abs_y(int gy, int sh) { return "\"axis\":\"y\",\"value\":" + std::to_string(static_cast<long>(gy) * 32767 / (sh - 1)) + "}"; }

void test_title_bar_close_and_scale() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("w4bar");
    const std::string dir = runtime_socket_dir(root.string());
    CHECK(!dir.empty());
    if (dir.empty()) return;
    const GuestSsh g = pinned_ssh(root);
    FakeGuest guest;
    auto screen = std::make_unique<FakeScreen>(dir, 400, 300);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    ws.set_spawn_for_tests(guest.spawn());
    wsm::desktop::HostEvents he;
    ws.bind_input(he);
    ws.start();
    const uint64_t id = WindowStreamer::kIdBase | 7;
    ws.handle_watch_line("S 400 300");
    ws.handle_watch_line("W 7|42|0|0|0|400|300|TextEdit|com.apple.TextEdit");
    CHECK(wait_until([&] { return has(sink.calls(), "present " + std::to_string(id)); }, 5000));
    CHECK(wait_until([&] { return ws.hit_title(id, 300, 8) == TitleHit::Caption; }, 5000));   // final review I2 (a)
    const auto press = [&](int x, int y) {
        screen->clear();
        he.pointer(id, x, y);
        he.button(id, "left", true);
        he.button(id, "left", false);
    };
    // Caption: the desktop moves the window; nothing goes to the guest.
    press(300, 8);
    CHECK(has(sink.calls(), "move " + std::to_string(id)));
    CHECK(!screen->sent("\"button\":\"left\"", 300));
    // Yellow: minimised on the desktop, not in macOS (L-330). Green: maximised.
    press(49, 26);
    CHECK(has(sink.calls(), "state " + std::to_string(id) + " minimized"));
    press(72, 26);
    CHECK(has(sink.calls(), "state " + std::to_string(id) + " maximized"));
    CHECK(screen->sent(abs_x(72, 400)));          // the pointer moves still go
    CHECK(!screen->sent("\"button\":\"left\"", 300));   // but no press reached the guest
    // A plain spot of the content is an ordinary click.
    press(200, 200);
    CHECK(screen->sent("\"down\":true,\"button\":\"left\""));

    // ui_scale 1.5: (150, 75) surface px are guest (g.x + 100, g.y + 50).
    sink.scale = 1.5f;
    screen->clear();
    he.pointer(id, 150, 75);
    CHECK(screen->sent(abs_x(100, 400)) && screen->sent(abs_y(50, 300)));
    sink.scale = 1.0f;
    // pointer_mapping_ignores_host_scale (P6 G2): GNOME at 150 % changes nothing; logical px / ui_scale only.
    sink.set_stats(id, {0, 0, 1.5});
    screen->clear();
    he.pointer(id, 100, 50);
    CHECK(screen->sent(abs_x(100, 400)) && screen->sent(abs_y(50, 300)));

    // Close (GNOME's button, Alt+F4): the red button at (close_x, btn_y), then a graceful quit.
    screen->clear();
    he.close(id);
    CHECK(screen->sent(abs_x(26, 400)) && screen->sent(abs_y(26, 300)));
    CHECK(screen->sent("\"down\":true,\"button\":\"left\""));
    // beta.1's 2.5 s grace after the last window went: lists keep coming until the quit starts.
    CHECK(wait_until([&] { ws.handle_watch_line("W "); return guest.ran("tell application id"); }, 15000));   // final review I2: room on a loaded host
    CHECK(guest.ran("com.apple.TextEdit"));
    CHECK(!guest.ran("kill"));
    ws.stop();
    screen.reset();
    fs::remove_all(root);
}

// Final review I1: a new host connection (quinced: on_connected -> rescale) gets every window's pixels
// again, though they did not change, and parents are made before their popups.
void test_reconnect_repaints() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("reconnect");
    const std::string dir = runtime_socket_dir(root.string());
    CHECK(!dir.empty());
    if (dir.empty()) return;
    auto screen = std::make_unique<FakeScreen>(dir, 400, 300);
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.start();
    const std::string top = std::to_string(WindowStreamer::kIdBase | 7), menu = std::to_string(WindowStreamer::kIdBase | 5);
    ws.handle_watch_line("S 400 300");
    const auto presented = [&] { const auto c = sink.calls(); return has(c, "present " + top + " ") && has(c, "present " + menu + " "); };
    // wid 5 sorts before its parent 7: the first list makes only 7; the menu, moved, is made under it.
    ws.handle_watch_line("W 5|42|101|30|40|100|80|TextEdit|com.apple.TextEdit;7|42|0|0|0|400|300|TextEdit|com.apple.TextEdit");
    ws.handle_watch_line("W 5|42|101|30|41|100|80|TextEdit|com.apple.TextEdit;7|42|0|0|0|400|300|TextEdit|com.apple.TextEdit");
    CHECK(sink.desc(WindowStreamer::kIdBase | 5).popup);
    CHECK(wait_until(presented, 5000));
    for (int i = 0; i < 20; ++i) {   // until a quiet stretch: the screen does not change, so nothing is presented
        sink.clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        const auto c = sink.calls();
        if (!has(c, "present " + top + " ") && !has(c, "present " + menu + " ")) break;
    }
    sink.clear();
    ws.rescale();   // the new host's surfaces
    const auto c = sink.calls();
    const auto at = [&](const std::string& line) { return std::find_if(c.begin(), c.end(), [&](const std::string& s) { return s.rfind(line, 0) == 0; }) - c.begin(); };
    CHECK(at("upsert " + top + " ") < at("upsert " + menu + " ") && at("upsert " + menu + " ") < static_cast<long>(c.size()));
    CHECK(wait_until(presented, 5000));
    ws.stop();
    screen.reset();
    fs::remove_all(root);
}

// ---- P3 W6: files dropped on a Mac window ----

void test_parse_uri_list() {
    const auto a = parse_uri_list("file:///home/u/a%20b.txt\r\n# c\r\nhttp://x/y\r\nfile://otherhost/z\r\n");
    CHECK(a == std::vector<std::string>{"/home/u/a b.txt"});
    CHECK(parse_uri_list("file://localhost/x\nfile:///y%00z\nfile:///bad%zz\nfile:///t%\n\nfile:///ok") ==
          (std::vector<std::string>{"/x", "/ok"}));
    CHECK(parse_uri_list("file:///home/u/Quince-share/%2e%2e/.ssh/id_ed25519") ==
          std::vector<std::string>{"/home/u/Quince-share/../.ssh/id_ed25519"});   // uri_percent_dotdot: decoded here, refused by open_dropped_files
    std::string many;
    for (int i = 0; i < 65; ++i) many += "file:///f" + std::to_string(i) + "\r\n";
    CHECK(parse_uri_list(many).size() == 64);
    CHECK(parse_uri_list(std::string(65537, '#')).empty());
    CHECK(parse_uri_list("").empty());
}

struct DropRig {
    fs::path root, home;
    FakeSink sink;
    GuestLink link = idle_link();
    std::unique_ptr<WindowStreamer> ws;
    fs::path log;   // every argv, and the script on the stdin of each ssh (the guest command goes there)
    struct Guest { DropRig* r; bool ran(const std::string& part) const { std::ifstream f(r->log); std::stringstream s; s << f.rdbuf(); return s.str().find(part) != std::string::npos; } } guest{this};
    DropRig(const std::string& tag) {
        root = temp_root(tag);
        home = fs::canonical(root) / "home";
        fs::create_directories(home / "Quince-share");
        fs::create_directories(home / ".ssh");
        fs::create_directories(home / "other" / "dir");
        ::setenv("HOME", home.c_str(), 1);
        const GuestSsh g = pinned_ssh(root);
        ws = std::make_unique<WindowStreamer>(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
        log = root / "guest.log";
        ws->set_spawn_for_tests([this](const std::vector<std::string>& a, int* out, int* in, bool merge) -> pid_t {
            std::string all;
            for (const auto& s : a) all += s + " ";
            { std::ofstream(log, std::ios::app) << "ARGV " << all << "\n"; }
            const std::string l = log.string();   // the persistent zsh session answers each line; other ssh calls get their script once
            const std::string sh = all.find("zsh -s") != std::string::npos
                ? "while IFS= read -r x; do printf '%s\\n' \"$x\" >> '" + l + "'; echo \"__WSM_RC__ 0\"; done"
                : in ? "cat >> '" + l + "'; echo __WSM_RC__ 0" : "true";
            return wsm::runtime::detail::spawn_ssh({"/bin/sh", "-c", sh}, out, in, merge);
        });
        ws->set_share("http://127.0.0.1:1/share", true);
        ws->set_share_list([h = home] { return std::vector<Share>{{"Quince-share", h / "Quince-share", DriveAccess::ReadWrite}}; });
        ws->handle_watch_line("S 64 48");
        ws->handle_watch_line("W 7|42|0|8|8|32|24|TextEdit|com.apple.TextEdit");
    }
    uint64_t win() const { return WindowStreamer::kIdBase | 7; }
    bool settled() { return wait_until([&] { return ws->helper_count() == 0; }, 5000); }
    ~DropRig() { ws->stop(); fs::remove_all(root); }
};
void touch(const fs::path& p, const char* s = "x") { std::ofstream(p) << s; }

void test_drop_files() {
    const std::string home_env = std::getenv("HOME") ? std::getenv("HOME") : "";
    {   // inside a share: opened in place, nothing copied
        DropRig r("w6share");
        touch(r.home / "Quince-share" / "a.txt");
        r.ws->open_dropped_files(r.win(), {(r.home / "Quince-share" / "a.txt").string()});
        CHECK(r.settled());
        CHECK(r.guest.ran("open -b com.apple.TextEdit \"$HOME/Linux/Quince-share/a.txt\""));
        CHECK(!r.guest.ran("scp"));
    }
    {   // a regular file outside every share: copied, then opened
        DropRig r("w6copy");
        touch(r.home / "other" / "a b.txt");
        r.ws->open_dropped_files(r.win(), {(r.home / "other" / "a b.txt").string()});
        CHECK(r.settled());
        CHECK(r.guest.ran("scp"));
        CHECK(r.guest.ran("wsm@127.0.0.1:Downloads/WSM/a_b.txt"));
        CHECK(r.guest.ran("open -b com.apple.TextEdit \"$HOME/Downloads/WSM/a_b.txt\""));
    }
    {   // protected (~/.ssh), also through ".." and a symlink; a folder outside the shares
        DropRig r("w6refuse");
        touch(r.home / ".ssh" / "id_ed25519", "secret");
        fs::create_symlink(r.home / ".ssh" / "id_ed25519", r.home / "other" / "link");
        r.ws->open_dropped_files(r.win(), {(r.home / ".ssh" / "id_ed25519").string(),
                                           (r.home / "Quince-share" / ".." / ".ssh" / "id_ed25519").string(),
                                           (r.home / "other" / "link").string(), (r.home / "other" / "dir").string(),
                                           "relative.txt", (r.home / "nope").string()});
        CHECK(r.settled());
        CHECK(!r.guest.ran("scp"));
        CHECK(!r.guest.ran("open -b"));
    }
    {   // W7 launch with files: the same checks, for an app by bundle id (no window needed)
        DropRig r("w7files");
        touch(r.home / "Quince-share" / "b.txt");
        touch(r.home / ".ssh" / "id_ed25519", "secret");
        r.ws->open_files("com.apple.Notes", {(r.home / "Quince-share" / "b.txt").string(), (r.home / ".ssh" / "id_ed25519").string()});
        CHECK(r.settled());
        CHECK(r.guest.ran("open -b com.apple.Notes \"$HOME/Linux/Quince-share/b.txt\""));
        CHECK(r.guest.ran("Quince-share/b.txt\" 2>&1"));   // the protected key was not added after it
    }
    if (!home_env.empty()) ::setenv("HOME", home_env.c_str(), 1);
}

// W7: bind_input fills the clipboard callbacks and keeps the owner's display_lost (merge, not overwrite).
void test_bind_input_clipboard() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("w7bind");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    int lost = 0;
    wsm::desktop::HostEvents h;
    h.display_lost = [&] { ++lost; };
    ws.bind_input(h);
    CHECK(h.host_selection && h.clipboard_on && h.pointer && h.display_lost);
    CHECK(h.fractional_scale_on && !h.fractional_scale_on());   // P6 G2: off by default
    ws.set_fractional_scale(true);
    CHECK(h.fractional_scale_on());
    h.display_lost();
    CHECK(lost == 1);
    CHECK(h.clipboard_on());
    ws.set_clipboard_enabled(false);   // Settings > clipboard off: the host must not read the selection
    CHECK(!h.clipboard_on());
    ws.set_clipboard_enabled(true);
    CHECK(h.clipboard_on());
    fs::remove_all(root);
}

// P6 N2b: text through the pasteboard helper and Command+V, in order with keys, never in argv or a log.
void test_text_channel() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("n2b");
    const std::string dir = runtime_socket_dir(root.string());
    CHECK(!dir.empty());
    if (dir.empty()) return;
    fs::create_directories(root / "logs");
    const GuestSsh g = pinned_ssh(root);
    auto screen = std::make_unique<FakeScreen>(dir, 400, 300);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    const fs::path glog = root / "helper.log";
    std::mutex amu;
    std::vector<std::string> argvs;
    std::atomic<bool> mute{false};   // review I1: a helper that never answers (a wedged guest)
    const size_t script_len = std::string(kTextHelperScript).size();
    ws.set_spawn_for_tests([&](const std::vector<std::string>& a, int* out, int* in, bool merge) -> pid_t {
        std::string all;
        for (const auto& s : a) all += s + " ";
        { std::lock_guard<std::mutex> l(amu); argvs.push_back(all); }
        std::string sh = "true";
        if (all.find("zsh -s") != std::string::npos) sh = "while IFS= read -r l; do echo \"__WSM_RC__ 0\"; done";
        else if (all.find("dd bs=1 count=") != std::string::npos && mute.load())
            sh = "dd bs=1 count=" + std::to_string(script_len) + " of=/dev/null 2>/dev/null; exec sleep 60";
        else if (all.find("dd bs=1 count=") != std::string::npos)   // the helper: the script first, then one reply a command
            sh = "dd bs=1 count=" + std::to_string(script_len) + " of=/dev/null 2>/dev/null; while IFS= read -r l; do "
                 "printf '%s\\n' \"$l\" >> '" + glog.string() + "'; case \"$l\" in 'S RkFJTA==') echo err;; 'S RElF') exit 0;; R) if [ -e '" + (root / "r-err").string() + "' ]; then echo err; else echo ok; fi;; *) echo ok;; esac; done";
        return wsm::runtime::detail::spawn_ssh({"/bin/sh", "-c", sh}, out, in, merge);
    });
    wsm::desktop::HostEvents he;
    ws.bind_input(he);
    ws.start();
    const uint64_t id = WindowStreamer::kIdBase | 7;
    ws.handle_watch_line("S 400 300");
    ws.handle_watch_line("W 7|42|0|0|0|400|300|TextEdit|com.apple.TextEdit");
    const auto kq = [](const std::string& q, bool down) {
        return std::string("\"down\":") + (down ? "true" : "false") + ",\"key\":{\"type\":\"qcode\",\"data\":\"" + q + "\"";
    };
    const auto key = [&](uint32_t code, bool down, const wsm::desktop::KeyInfo& info = {}) {
        wsm::proto::InputKeyEvent e{};
        e.window_id = id; e.evdev_code = code; e.pressed = down;
        return ws.on_key(e, info);
    };
    const auto all_qmp = [&] {
        std::lock_guard<std::mutex> l(screen->mu);
        std::string s;
        for (const auto& x : screen->lines) s += x + "\n";
        return s;
    };
    // Each part after the one before it, in QMP order.
    const auto in_order = [&](const std::vector<std::string>& parts) {
        const std::string s = all_qmp();
        size_t at = 0;
        for (const auto& p : parts) {
            const size_t f = s.find(p, at);
            if (f == std::string::npos) { std::cerr << "not in order: " << p << "\n"; return false; }
            at = f + p.size();
        }
        return true;
    };
    const auto slurp = [](const fs::path& p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); };
    const auto helper_started = [&] {
        std::lock_guard<std::mutex> l(amu);
        return std::any_of(argvs.begin(), argvs.end(), [](const std::string& s) { return s.find("osascript") != std::string::npos; });
    };
    // textInput off (the default): German Y stays the positional key and no helper starts.
    wsm::desktop::KeyInfo de_y; de_y.produced = U'z'; de_y.level1_sym = 'z';
    CHECK(key(KEY_Y, true, de_y) && key(KEY_Y, false, de_y));
    CHECK(screen->sent(kq("y", false)));
    he.text(id, "x");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!helper_started() && !fs::exists(glog));
    // On: Shift held, "Ö" as text, then b: Shift is lifted around Command+V and b waits for the paste.
    ws.set_text_input(true);
    screen->clear();
    const std::string secret = "\xc3\x96pw";
    CHECK(key(KEY_LEFTSHIFT, true));
    he.text(id, secret);
    CHECK(key(KEY_LEFTSHIFT, false) && key(KEY_B, true) && key(KEY_B, false));
    CHECK(screen->sent(kq("b", false), 5000));
    CHECK(in_order({kq("shift", true), kq("shift", false), kq("meta_l", true), kq("v", true), kq("v", false),
                    kq("meta_l", false), kq("shift", true), kq("shift", false), kq("b", true), kq("b", false)}));
    CHECK(wait_until([&] { return slurp(glog).find("\nR\n") != std::string::npos; }, 3000));
    CHECK(slurp(glog) == "S " + wsm::runtime::base64_encode(secret) + "\nR\n");
    // Review M4: one aggregate line a minute (count, max latency), never a line per paste.
    CHECK(wait_until([&] { return slurp(root / "logs" / "window-stream.log").find("text: 1 paste(s), max ") != std::string::npos; }, 3000));
    // A German key routed as text takes the same way.
    screen->clear();
    CHECK(key(KEY_Y, true, de_y) && key(KEY_Y, false, de_y));
    CHECK(screen->sent(kq("v", true), 5000));
    CHECK(wait_until([&] { return slurp(glog).find("S " + wsm::runtime::base64_encode("z") + "\nR\n") != std::string::npos; }, 3000));
    // err from the helper: restored, dropped (logged by length only), and the keys after it still go.
    screen->clear();
    he.text(id, "FAIL");
    CHECK(key(KEY_B, true) && key(KEY_B, false));
    CHECK(screen->sent(kq("b", false), 5000));
    CHECK(all_qmp().find(kq("meta_l", true)) == std::string::npos);
    CHECK(slurp(glog).find("S RkFJTA==\nR\n") != std::string::npos);
    CHECK(wait_until([&] { return slurp(root / "logs" / "window-stream.log").find("text: dropped 4 bytes (err)") != std::string::npos; }, 3000));
    // Security review I1: invalid UTF-8 and text over the cap never reach the helper.
    const std::string before = slurp(glog);
    he.text(id, "\xff\xfe");
    he.text(id, std::string(kTextMax + 1, 'a'));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(slurp(glog) == before);
    CHECK(slurp(root / "logs" / "window-stream.log").find(" bytes in ") == std::string::npos);
    // Review I1: the helper dies: the text is dropped, and for 5 s new text is dropped at once (no new helper,
    // no held input). Then a helper that never answers: three queued texts free the input after one timeout.
    const auto helpers = [&] {
        std::lock_guard<std::mutex> l(amu);
        return std::count_if(argvs.begin(), argvs.end(), [](const std::string& s) { return s.find("osascript") != std::string::npos; });
    };
    CHECK(helpers() == 1);   // one helper for every text so far (it lives on the worker thread: PDEATHSIG)
    // Review N2: "err" to the restore means the helper is alive: no fail-fast, the next text is pasted.
    std::ofstream(root / "r-err") << "1";
    screen->clear();
    he.text(id, "r1");
    CHECK(screen->sent(kq("meta_l", true), 5000));
    CHECK(wait_until([&] { return slurp(glog).find("S " + wsm::runtime::base64_encode("r1") + "\nR\n") != std::string::npos; }, 3000));
    fs::remove(root / "r-err");
    screen->clear();
    he.text(id, "r2");
    CHECK(screen->sent(kq("meta_l", true), 3000));
    CHECK(wait_until([&] { return slurp(glog).find("S " + wsm::runtime::base64_encode("r2") + "\nR\n") != std::string::npos; }, 3000));
    CHECK(helpers() == 1);
    mute = true;
    screen->clear();
    he.text(id, "DIE");   // the running helper is told to exit below; it ends without a reply
    CHECK(key(KEY_C, true) && key(KEY_C, false));
    CHECK(screen->sent(kq("c", false), 3000));
    const auto n0 = helpers();
    screen->clear();
    const auto t0 = std::chrono::steady_clock::now();
    he.text(id, "q");
    CHECK(key(KEY_D, true) && key(KEY_D, false));
    CHECK(screen->sent(kq("d", false), 1000));
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1) && helpers() == n0);
    std::this_thread::sleep_for(std::chrono::milliseconds(5200));
    screen->clear();
    const auto t1 = std::chrono::steady_clock::now();
    he.text(id, "1"); he.text(id, "2"); he.text(id, "3");
    CHECK(key(KEY_E, true) && key(KEY_E, false));
    CHECK(screen->sent(kq("e", false), 14000));
    const auto waited = std::chrono::steady_clock::now() - t1;
    CHECK(waited >= std::chrono::milliseconds(kTextHelperStartMs - 500) && waited < std::chrono::milliseconds(kTextHelperStartMs + 3000));
    CHECK(helpers() == n0 + 1 && all_qmp().find(kq("meta_l", true)) == std::string::npos);
    ws.stop();
    // text_never_in_argv: no argv holds the text or its base64; the log holds no text.
    {
        std::lock_guard<std::mutex> l(amu);
        for (const auto& a : argvs)
            for (const std::string& t : {secret, wsm::runtime::base64_encode(secret), std::string("FAIL"), std::string("RkFJTA==")})
                CHECK(a.find(t) == std::string::npos);
    }
    const std::string slog = slurp(root / "logs" / "window-stream.log");
    CHECK(slog.find("FAIL") == std::string::npos && slog.find(secret) == std::string::npos);
    screen.reset();
    fs::remove_all(root);
}

int main() {
    test_parse_watch_line();
    test_apply_window_list();
    test_thread_names_and_stats();
    test_guest_triggers_no_host_spawn();
    test_vnc_frames_and_qmp_input();
    test_icon_tar();
    test_helpers_bounded();
    test_stalled_mount_stop();
    test_icon_copy_capped();
    test_stalled_qmp_stop();
    test_title_hit_and_rules();
    test_popups_focus_configure();
    test_launch_token();
    test_quick_sudo_password();
    test_title_bar_close_and_scale();
    test_reconnect_repaints();
    test_parse_uri_list();
    test_drop_files();
    test_bind_input_clipboard();
    test_text_channel();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
    std::cout << "ok\n";
    return 0;
}
