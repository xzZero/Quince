// P3 W2: WindowStreamer on Linux, against a FakeSink and fake VNC and QMP peers (no compositor, no VM).
#include "wsm/guest_link.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/ssh_tools.hpp"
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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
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
    sink.set_stats(WindowStreamer::kIdBase | 7, {5, 2});
    const std::string body = ws.debug_json();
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
            he.key(WindowStreamer::kIdBase | 7, KEY_RIGHTCTRL, true);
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
    }
    vnc_done = true;
    const auto t0 = std::chrono::steady_clock::now();
    ws.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));   // every thread joined, promptly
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

// Important 1: finished helpers are joined as new ones start; the live count stays bounded.
void test_helpers_bounded() {
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("helpers");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.handle_watch_line("S 64 48");   // watching: host clipboard changes go to the guest
    size_t most = 0;
    std::string err;
    for (int i = 0; i < 500; ++i) {
        ws.set_guest_clipboard("copy " + std::to_string(i));   // one helper each (quick fails fast: no ssh)
        ws.launch_app("com.apple.TextEdit", err);
        most = std::max(most, ws.helper_count());
    }
    CHECK(most <= 64);
    CHECK(wait_until([&] { return ws.helper_count() == 0; }, 3000));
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
    if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
    std::cout << "ok\n";
    return 0;
}
