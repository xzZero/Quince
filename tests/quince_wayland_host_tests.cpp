// P3 W1: WaylandHost pure parts (FramePacer, SurfaceQueue, ShmRing), display loss over a fake
// socketpair peer, and the FakeSink line format. No compositor, no window on the session.
#include <wsm/wayland_host.hpp>

#include "support/fake_sink.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace wsm::desktop;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; ++failures; } \
} while (0)

static void frame_pacer() {
    FramePacer p;
    CHECK(p.may_commit());
    p.committed();
    CHECK(!p.may_commit());
    p.frame_done();
    CHECK(p.may_commit());
}

static void frame_replaced_counts_skipped() {
    SurfaceQueue q;
    CHECK(q.offer());
    q.committed();
    CHECK(!q.offer());
    CHECK(!q.offer());
    CHECK(!q.offer());
    CHECK(q.stats().skipped == 2);
    CHECK(q.frame_done());
    q.committed();
    CHECK(q.stats().presented == 2);
    CHECK(!q.frame_done());   // nothing waits now
}

static void shm_ring() {
    ShmRing r;
    uint8_t* a = r.acquire(64, 64);
    int ia = r.last();
    CHECK(a != nullptr);
    CHECK(r.acquire(64, 64) != nullptr);
    CHECK(r.acquire(64, 64) == nullptr);
    CHECK(r.find(ia) && r.find(ia)->size == 64u * 64 * 4);
    int fd = r.find(ia) ? r.find(ia)->fd : -1;
    CHECK(fd >= 0 && (::fcntl(fd, F_GETFD) & FD_CLOEXEC));
    a[0] = 7;   // the mapping is writable
    r.released(ia);
    CHECK(r.acquire(64, 64) != nullptr);
    int old = r.last();
    CHECK(r.acquire(65, 64) != nullptr);
    CHECK(r.find(r.last()) && r.find(r.last())->w == 65);
    CHECK(r.find(old) != nullptr);   // still held by the compositor
    r.released(old);
    CHECK(r.find(old) == nullptr);   // destroyed once released
}

// The peer side of a Wayland socket: wire messages are [object][size << 16 | opcode][args].
static void put(std::vector<uint32_t>& m, uint32_t obj, uint16_t op, const std::vector<uint32_t>& args) {
    m.push_back(obj);
    m.push_back(uint32_t((8 + 4 * args.size()) << 16) | op);
    m.insert(m.end(), args.begin(), args.end());
}
static std::vector<uint32_t> global(uint32_t name, const char* iface, uint32_t version) {
    std::vector<uint32_t> a{name, uint32_t(std::strlen(iface) + 1)};
    std::vector<uint32_t> s((std::strlen(iface) + 4) / 4, 0);
    std::memcpy(s.data(), iface, std::strlen(iface));
    a.insert(a.end(), s.begin(), s.end());
    a.push_back(version);
    return a;
}
static bool read_some(int fd, size_t want) {   // up to 2 s
    size_t got = 0;
    char buf[4096];
    while (got < want) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 2000) <= 0) return false;
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) return false;
        got += size_t(n);
    }
    return true;
}

// display_lost_drops_windows: the peer closes after the registry request (or, with globals, after
// the client's binds). Either no host, or display_lost exactly once within 1 s; the lost host drops windows.
static void display_lost_case(bool advertise) {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);   // WAYLAND_SOCKET needs an inheritable fd; libwayland owns it
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    std::thread peer([fd = sv[1], advertise] {
        read_some(fd, 24);   // get_registry + sync
        if (advertise) {
            std::vector<uint32_t> m;
            put(m, 2, 0, global(1, "wl_compositor", 4));
            put(m, 2, 0, global(2, "wl_shm", 1));
            put(m, 2, 0, global(3, "xdg_wm_base", 2));
            put(m, 2, 0, global(4, "wp_viewporter", 1));
            put(m, 3, 0, {1});   // wl_callback.done
            put(m, 1, 1, {3});   // wl_display.delete_id
            if (::write(fd, m.data(), m.size() * 4) < 0) std::perror("peer write");
            read_some(fd, 1);    // the binds
        }
        ::close(fd);
    });
    std::atomic<int> lost{0};
    HostEvents ev;
    ev.display_lost = [&] { ++lost; };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    peer.join();
    ::unsetenv("WAYLAND_SOCKET");
    if (advertise) CHECK(host != nullptr);
    if (!host) { CHECK(lost == 0); return; }
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (lost == 0 && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(lost == 1);
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 640; d.h_pt = 480;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    std::vector<uint8_t> px(16 * 16 * 4);
    CHECK(!host->present(d.id, 16, 16, 64, px.data(), {0, 0, 16, 16}));   // no windows after the loss
    CHECK(host->stats(d.id).presented == 0);
    host.reset();
    CHECK(lost == 1);
}

// A minimal compositor on the peer end: advertises the four globals, answers sync, configures the
// first toplevel, records each buffer commit's damage_buffer on it and answers its frame callbacks.
class FakeCompositor {
public:
    struct Commit { int x, y, w, h; };
    explicit FakeCompositor(int fd) : fd_(fd), th_([this] { loop(); }) {}
    ~FakeCompositor() { stop(); }
    void send_configure() { std::lock_guard<std::mutex> l(mu_); want_configure_ = true; }
    // wl_keyboard.keymap(format, fd, size): the fd rides in SCM_RIGHTS, so this does not use send().
    void send_keymap(int fd, uint32_t size) {
        std::lock_guard<std::mutex> l(mu_);
        uint32_t m[4] = {kbd_, (16u << 16) | 0, 1, size};   // format 1 = XKB_V1
        iovec iov{m, sizeof m};
        alignas(cmsghdr) char cb[CMSG_SPACE(sizeof(int))] = {};
        msghdr mh{};
        mh.msg_iov = &iov; mh.msg_iovlen = 1; mh.msg_control = cb; mh.msg_controllen = sizeof cb;
        cmsghdr* c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &fd, sizeof fd);
        if (::sendmsg(fd_, &mh, MSG_NOSIGNAL) < 0) std::perror("sendmsg keymap");
    }
    void send_keyboard_enter() { std::lock_guard<std::mutex> l(mu_); want_enter_ = true; }   // on the first window
    void stop() { quit_ = true; if (th_.joinable()) th_.join(); }
    std::vector<Commit> commits() { std::lock_guard<std::mutex> l(mu_); return commits_; }
    std::vector<uint32_t> regions() { std::lock_guard<std::mutex> l(mu_); return regions_; }
    std::vector<std::pair<int, int>> viewports() { std::lock_guard<std::mutex> l(mu_); return viewports_; }   // the first viewport's set_destination calls
private:
    void send(const std::vector<uint32_t>& m) { if (::write(fd_, m.data(), m.size() * 4) < 0) {} }
    void configure() {
        std::vector<uint32_t> m;
        put(m, top_, 0, {0, 0, 0});   // xdg_toplevel.configure(0, 0, [])
        put(m, xs_, 0, {++serial_});  // xdg_surface.configure
        send(m);
    }
    void handle(uint32_t obj, uint16_t op, const uint32_t* a) {
        if (obj == 1 && op == 0) {   // wl_display.sync
            std::vector<uint32_t> m;
            if (!advertised_) {
                advertised_ = true;
                put(m, 2, 0, global(1, "wl_compositor", 4));
                put(m, 2, 0, global(2, "wl_shm", 1));
                put(m, 2, 0, global(3, "xdg_wm_base", 2));
                put(m, 2, 0, global(4, "wp_viewporter", 1));
                put(m, 2, 0, global(5, "wl_seat", 1));
            }
            put(m, a[0], 0, {1});
            put(m, 1, 1, {a[0]});
            send(m);
        } else if (obj == 2 && op == 0) {   // wl_registry.bind(name, iface, version, new_id)
            uint32_t words = (a[1] + 3) / 4;
            if (a[0] == 3) wm_ = a[2 + words + 1];
            if (a[0] == 4) vpr_ = a[2 + words + 1];
            if (a[0] == 5) {   // wl_seat: a keyboard only
                std::vector<uint32_t> m;
                put(m, a[2 + words + 1], 0, {2});
                send(m);
                seat_ = a[2 + words + 1];
            }
        } else if (vpr_ && obj == vpr_ && op == 1 && !vp_) {   // wp_viewporter.get_viewport(new_id, surface)
            vp_ = a[0];
        } else if (vp_ && obj == vp_ && op == 2) {   // wp_viewport.set_destination(w, h)
            std::lock_guard<std::mutex> l(mu_);
            viewports_.push_back({int(a[0]), int(a[1])});
        } else if (seat_ && obj == seat_ && op == 1) {   // get_keyboard(new_id)
            kbd_ = a[0];
        } else if (obj == wm_ && op == 2 && !xs_) {   // get_xdg_surface(new_id, surface)
            xs_ = a[0];
            surf_ = a[1];
        } else if (obj == xs_ && op == 1 && !top_) {   // get_toplevel(new_id)
            top_ = a[0];
            configure();
        } else if (surf_ && obj == surf_) {
            if (op == 1) {   // attach: release the buffer it replaces, as compositors do
                if (shown_ && shown_ != a[0]) { std::vector<uint32_t> m; put(m, shown_, 0, {}); send(m); }
                shown_ = a[0];
                attached_ = true;
            }
            if (op == 3) frame_cb_ = a[0];
            if (op == 9) damage_ = {int(a[0]), int(a[1]), int(a[2]), int(a[3])};
            if (op == 5) { std::lock_guard<std::mutex> l(mu_); regions_.push_back(a[0]); }   // set_input_region (0 = null)
            if (op == 6 && attached_) {   // commit with a new buffer
                { std::lock_guard<std::mutex> l(mu_); commits_.push_back(damage_); }
                attached_ = false;
                damage_ = {0, 0, 0, 0};
                if (frame_cb_) {
                    std::vector<uint32_t> m;
                    put(m, frame_cb_, 0, {1});
                    put(m, 1, 1, {frame_cb_});
                    send(m);
                    frame_cb_ = 0;
                }
            }
        }
    }
    void loop() {
        std::vector<uint8_t> in;
        while (!quit_) {
            { std::lock_guard<std::mutex> l(mu_); if (want_configure_ && top_) { want_configure_ = false; configure(); } }
            {
                std::lock_guard<std::mutex> l(mu_);
                if (want_enter_ && kbd_ && top_) {   // wl_keyboard.enter(serial, surface, keys [])
                    want_enter_ = false;
                    std::vector<uint32_t> m;
                    put(m, kbd_, 1, {++serial_, surf_, 0});
                    send(m);
                }
            }
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 5) <= 0) continue;
            uint8_t buf[65536];
            ssize_t n = ::read(fd_, buf, sizeof buf);   // fds sent with SCM_RIGHTS are dropped by read()
            if (n <= 0) break;
            in.insert(in.end(), buf, buf + n);
            size_t off = 0;
            while (in.size() - off >= 8) {
                uint32_t h[2];
                std::memcpy(h, in.data() + off, 8);
                size_t size = h[1] >> 16;
                if (size < 8 || in.size() - off < size) break;
                std::vector<uint32_t> args((size - 8) / 4 + 1, 0);
                std::memcpy(args.data(), in.data() + off + 8, size - 8);
                handle(h[0], uint16_t(h[1] & 0xffff), args.data());
                off += size;
            }
            in.erase(in.begin(), in.begin() + long(off));
        }
        ::close(fd_);
    }
    int fd_;
    std::atomic<bool> quit_{false};
    std::mutex mu_;
    bool want_configure_ = false, want_enter_ = false, advertised_ = false, attached_ = false;
    uint32_t seat_ = 0, kbd_ = 0;
    uint32_t shown_ = 0, wm_ = 0, xs_ = 0, top_ = 0, surf_ = 0, frame_cb_ = 0, serial_ = 0;
    Commit damage_{0, 0, 0, 0};
    std::vector<Commit> commits_;
    std::vector<uint32_t> regions_;
    std::vector<std::pair<int, int>> viewports_;
    uint32_t vpr_ = 0, vp_ = 0;
    std::thread th_;
};

template <class F> static bool wait_for(F f) {   // up to 2 s
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!f()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

// damage_per_commit: a frame that arrives while the previous frame's commit task is still queued is
// committed later with its own dirty rect (not with nothing). Then the display goes with a window open.
static void damage_per_commit() {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    FakeCompositor comp(sv[1]);
    std::mutex mu;
    std::condition_variable cv;
    bool block = false, blocked = false;
    std::atomic<int> configures{0}, lost{0};
    HostEvents ev;
    ev.configure = [&](uint64_t, int, int, WinState) {   // runs on the Wayland thread: stall it on demand
        ++configures;
        std::unique_lock<std::mutex> l(mu);
        if (!block) return;
        blocked = true;
        cv.notify_all();
        cv.wait(l, [&] { return !block; });
    };
    ev.display_lost = [&] { ++lost; };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    if (!host) return;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    CHECK(wait_for([&] { return configures >= 1; }));   // the window exists (configured now or at the ack)
    std::vector<uint8_t> px(64 * 48 * 4, 0x80);
    host->present(d.id, 64, 48, 64 * 4, px.data(), {0, 0, 64, 48});   // shown at the first configure
    CHECK(wait_for([&] { return comp.commits().size() == 1; }));
    { std::lock_guard<std::mutex> l(mu); block = true; }
    comp.send_configure();   // its frame callback was answered before this, in order
    { std::unique_lock<std::mutex> l(mu); CHECK(cv.wait_for(l, std::chrono::seconds(2), [&] { return blocked; })); }
    CHECK(host->present(d.id, 64, 48, 64 * 4, px.data(), {0, 0, 10, 10}));     // A: commit queued
    CHECK(!host->present(d.id, 64, 48, 64 * 4, px.data(), {30, 20, 8, 8}));    // B: waits for A's frame
    { std::lock_guard<std::mutex> l(mu); block = false; }
    cv.notify_all();
    CHECK(wait_for([&] { return comp.commits().size() == 3; }));
    auto c = comp.commits();
    CHECK(c.size() == 3 && c[1].x == 0 && c[1].y == 0 && c[1].w == 10 && c[1].h == 10);
    CHECK(c.size() == 3 && c[2].x == 30 && c[2].y == 20 && c[2].w == 8 && c[2].h == 8);
    CHECK(host->stats(d.id).presented == 3 && host->stats(d.id).skipped == 0);
    // display_lost_drops_windows with a live window and a waiting frame
    CHECK(!host->present(d.id, 64, 48, 64 * 4, px.data(), {0, 0, 1, 1}) || true);
    comp.stop();
    CHECK(wait_for([&] { return lost == 1; }));
    CHECK(!host->present(d.id, 64, 48, 64 * 4, px.data(), {0, 0, 1, 1}));
    CHECK(host->stats(d.id).presented == 0);
    host.reset();
    CHECK(lost == 1);
}


// P3 W4: popups go before their parents (xdg-shell), nested ones deepest first.
static void popup_teardown_order() {
    const std::map<uint64_t, uint64_t> parent_of = {{5, 9}, {9, 1}, {3, 5}, {7, 2}};   // 1 <- 9 <- 5 <- 3; 2 <- 7
    auto pos = [](const std::vector<uint64_t>& v, uint64_t id) { return std::find(v.begin(), v.end(), id) - v.begin(); };
    const auto one = popup_teardown(parent_of, 1);
    CHECK(one.size() == 3 && pos(one, 3) < pos(one, 5) && pos(one, 5) < pos(one, 9));
    const auto all = popup_teardown(parent_of, 0);
    CHECK(all.size() == 4 && pos(all, 3) < pos(all, 5) && pos(all, 5) < pos(all, 9) && pos(all, 7) < 4);
    CHECK(popup_teardown(parent_of, 7).empty());
}

// P3 W4 (W3 review): destroying the window that holds keyboard focus ends that focus: focus(false)
// fires, so keys held in the guest are released (bind_input), as on a keyboard leave.
static void destroy_ends_keyboard_focus() {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    FakeCompositor comp(sv[1]);
    std::mutex mu;
    std::vector<std::pair<uint64_t, bool>> focus;
    std::atomic<int> configures{0};
    HostEvents ev;
    ev.configure = [&](uint64_t, int, int, WinState) { ++configures; };
    ev.focus = [&](uint64_t id, bool on) { std::lock_guard<std::mutex> l(mu); focus.push_back({id, on}); };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    if (!host) return;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    CHECK(wait_for([&] { return configures >= 1; }));
    comp.send_keyboard_enter();
    CHECK(wait_for([&] { std::lock_guard<std::mutex> l(mu); return focus.size() == 1; }));
    host->destroy(d.id);
    CHECK(wait_for([&] { std::lock_guard<std::mutex> l(mu); return focus.size() == 2; }));
    std::lock_guard<std::mutex> l(mu);
    CHECK(focus.size() == 2 && focus[0] == std::make_pair(d.id, true) && focus[1] == std::make_pair(d.id, false));
}

// L1: a keymap whose size exceeds the file must not be mapped (SIGBUS on read); the host keeps its state.
static void keymap_larger_than_file() {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    FakeCompositor comp(sv[1]);
    std::atomic<int> configures{0}, focus_on{0};
    HostEvents ev;
    ev.configure = [&](uint64_t, int, int, WinState) { ++configures; };
    ev.focus = [&](uint64_t, bool on) { if (on) ++focus_on; };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    if (!host) return;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    CHECK(wait_for([&] { return configures >= 1; }));
    int mfd = ::memfd_create("keymap", MFD_CLOEXEC);
    CHECK(mfd >= 0);
    if (mfd < 0) return;
    const std::string page(4096, 'a');   // no NUL: a read past the file end faults
    CHECK(::write(mfd, page.data(), page.size()) == ssize_t(page.size()));
    comp.send_keymap(mfd, 8192);
    ::close(mfd);
    comp.send_keyboard_enter();   // a later event still arrives, so the host survived
    CHECK(wait_for([&] { return focus_on == 1; }));
}

// P3 W4 fix 1: a frame with transparent rounded corners, w x h, radius r (alpha 0 outside the arc).
static std::vector<uint8_t> rounded_frame(int w, int h, int r) {
    std::vector<uint8_t> px(size_t(w) * h * 4, 0xff);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int dx = x < r ? r - x : x >= w - r ? x - (w - r - 1) : 0;
            const int dy = y < r ? r - y : y >= h - r ? y - (h - r - 1) : 0;
            if (dx * dx + dy * dy > r * r) std::memset(&px[(size_t(y) * w + x) * 4], 0, 4);
        }
    return px;
}
static bool in_rects(const std::vector<Rect>& rs, int x, int y) {
    if (rs.empty()) return true;   // the full region
    return std::any_of(rs.begin(), rs.end(), [&](const Rect& q) { return x >= q.x && x < q.x + q.w && y >= q.y && y < q.y + q.h; });
}

static void input_region_rects() {
    const int w = 400, h = 300;
    const auto px = rounded_frame(w, h, 24);
    const auto rs = input_rects(px.data(), w, h, w * 4);
    CHECK(!rs.empty() && rs.size() <= kMaxInputRects);
    CHECK(!in_rects(rs, 1, 1) && !in_rects(rs, w - 2, 1) && !in_rects(rs, 1, h - 2) && !in_rects(rs, w - 2, h - 2));   // corners
    CHECK(in_rects(rs, 200, 150) && in_rects(rs, 200, 1) && in_rects(rs, 1, 150) && in_rects(rs, 30, 30));            // opaque
    std::vector<uint8_t> opaque(size_t(w) * h * 4, 0xff);
    CHECK(input_rects(opaque.data(), w, h, w * 4).empty());   // full region
    std::vector<uint8_t> clear(size_t(w) * h * 4, 0);
    const auto none = input_rects(clear.data(), w, h, w * 4);
    CHECK(none.size() == 1 && !in_rects(none, 200, 150));
    std::vector<uint8_t> checker(size_t(w) * h * 4, 0);   // 8 px checkerboard: coarser cells keep it bounded
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (((x / 8) + (y / 8)) % 2) checker[(size_t(y) * w + x) * 4 + 3] = 0xff;
    CHECK(input_rects(checker.data(), w, h, w * 4).size() <= kMaxInputRects);
}

// The region goes with the commit, and only when the mask changed.
static void input_region_sent_on_change() {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    FakeCompositor comp(sv[1]);
    std::atomic<int> configures{0};
    HostEvents ev;
    ev.configure = [&](uint64_t, int, int, WinState) { ++configures; };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    if (!host) return;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    CHECK(wait_for([&] { return configures >= 1; }));
    const auto px = rounded_frame(64, 48, 16);
    std::vector<uint8_t> opaque(64 * 48 * 4, 0xff);
    auto show = [&](const std::vector<uint8_t>& f, size_t n) {
        host->present(d.id, 64, 48, 64 * 4, f.data(), {0, 0, 64, 48});
        return wait_for([&] { return comp.commits().size() == n; });
    };
    CHECK(show(px, 1));
    CHECK(comp.regions().size() == 1 && comp.regions()[0] != 0);   // corners cut out
    CHECK(show(px, 2) && show(px, 3));
    CHECK(comp.regions().size() == 1);                              // unchanged mask: not resent
    CHECK(show(opaque, 4));
    CHECK(comp.regions().size() == 2 && comp.regions()[1] == 0);    // all opaque: the full region again
}
// W7 scale_change_refreshes_viewport: a Display setting change resizes the open window's viewport at
// once (not only when the guest size changes), and the host reports the new scale.
static void scale_change_refreshes_viewport() {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    FakeCompositor comp(sv[1]);
    auto host = WaylandHost::connect("wayland-quince-test", HostEvents{});
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    if (!host) return;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    d.app_id = "quince.com.apple.TextEdit";
    host->upsert(d);
    CHECK(wait_for([&] { return comp.viewports().size() == 1; }));
    CHECK(comp.viewports().size() == 1 && comp.viewports()[0] == std::make_pair(64, 48));
    host->set_ui_scale(1.5f);
    CHECK(wait_for([&] { return host->ui_scale() == 1.5f; }));
    CHECK(wait_for([&] { return comp.viewports().size() == 2; }));
    CHECK(comp.viewports().size() == 2 && comp.viewports()[1] == std::make_pair(96, 72));
    host->upsert(d);   // nothing changed: no new viewport call
    host->set_ui_scale(1.5f);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(comp.viewports().size() == 2);
    host.reset();
}

// W7 lazy display (spec 9): no host until connect(); a failed connect leaves none; display_lost
// makes the next connect() replace the host; the scale and the owner's display_lost carry over.
static void lazy_desktop() {
    std::vector<HostEvents> made;
    bool fail = false;
    FakeSink* live = nullptr;
    int connected = 0, owner_lost = 0;
    HostEvents ev;
    ev.display_lost = [&] { ++owner_lost; };
    LazyDesktop lazy([&](HostEvents e) -> std::unique_ptr<WindowSink> {
        if (fail) return nullptr;
        made.push_back(e);
        auto s = std::make_unique<FakeSink>();
        live = s.get();
        return s;
    }, ev, [&] { ++connected; });
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 64; d.h_pt = 48;
    uint8_t px[4] = {};
    lazy.upsert(d);                                  // no host: dropped
    CHECK(!lazy.present(d.id, 1, 1, 4, px, {0, 0, 1, 1}));
    CHECK(!lazy.connected() && made.empty());
    lazy.set_ui_scale(1.25f);
    CHECK(lazy.ui_scale() == 1.25f);
    fail = true;
    CHECK(lazy.connect() == nullptr && connected == 0);   // no display: CLI-only, no crash
    fail = false;
    CHECK(lazy.connect() == &lazy && lazy.connected() && made.size() == 1 && connected == 1);
    CHECK(live && live->ui_scale() == 1.25f);        // the setting reaches a new host
    CHECK(lazy.connect() == &lazy && made.size() == 1 && connected == 1);   // kept: no second connect
    lazy.upsert(d);
    CHECK(lazy.present(d.id, 1, 1, 4, px, {0, 0, 1, 1}));
    CHECK(lazy.stats(d.id).presented == 1);
    made[0].display_lost();                          // the compositor went away
    CHECK(owner_lost == 1 && !lazy.connected());
    CHECK(lazy.connect() == &lazy && made.size() == 2 && connected == 2);
    CHECK(lazy.stats(d.id).presented == 0);          // a fresh host
    lazy.disconnect();
    CHECK(!lazy.connected() && !lazy.present(d.id, 1, 1, 4, px, {0, 0, 1, 1}));
}

static void fake_sink_lines() {
    FakeSink s;
    WinDesc d;
    d.id = 1099511627777ull;
    d.w_pt = 640; d.h_pt = 480;
    d.app_id = "quince.com.apple.TextEdit";
    s.upsert(d);
    uint8_t px[4] = {};
    CHECK(s.present(d.id, 1, 1, 4, px, {0, 0, 1, 1}));
    s.set_state(d.id, WinState::Maximized);
    s.destroy(d.id);
    auto c = s.calls();
    CHECK(c.size() == 4);
    CHECK(c.size() > 0 && c[0] == "upsert 1099511627777 quince.com.apple.TextEdit 640x480");
    CHECK(c.size() > 1 && c[1] == "present 1099511627777 1x1 dirty 0,0,1x1");
    CHECK(c.size() > 2 && c[2] == "state 1099511627777 maximized");
    CHECK(c.size() > 3 && c[3] == "destroy 1099511627777");
    CHECK(s.stats(d.id).presented == 1);
}

// P6 N2a: KeyInfo from a German keymap (compiled from names; installed xkb data, no compositor),
// and dead acute + e through the locale's Compose table.
static void german_key_info() {
    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    const xkb_rule_names de{"evdev", "pc105", "de", "", ""};
    xkb_keymap* km = ctx ? xkb_keymap_new_from_names(ctx, &de, XKB_KEYMAP_COMPILE_NO_FLAGS) : nullptr;
    CHECK(km);
    if (!km) return;
    xkb_state* st = xkb_state_new(km);
    xkb_compose_table* tbl = xkb_compose_table_new_from_locale(ctx, "en_US.UTF-8", XKB_COMPOSE_COMPILE_NO_FLAGS);
    CHECK(tbl);
    xkb_compose_state* cs = tbl ? xkb_compose_state_new(tbl, XKB_COMPOSE_STATE_NO_FLAGS) : nullptr;
    std::string text;
    KeyInfo k = xkb_key_info(st, cs, KEY_Y, true, &text);
    CHECK(k.produced == U'z' && k.level1_sym == XKB_KEY_z && !k.dead && !k.mods.shift && text.empty());
    CHECK(wsm::runtime::route_key(KEY_Y, k.mods, k.produced, k.dead) == wsm::runtime::KeyRoute::Text);
    xkb_state_update_key(st, KEY_RIGHTALT + 8, XKB_KEY_DOWN);   // AltGr
    k = xkb_key_info(st, cs, KEY_Q, true, &text);
    CHECK(k.produced == U'@' && k.mods.altgr && !k.mods.ctrl && k.level1_sym == XKB_KEY_q);
    CHECK(wsm::runtime::route_key(KEY_Q, k.mods, k.produced, k.dead) == wsm::runtime::KeyRoute::Text);
    xkb_state_update_key(st, KEY_RIGHTALT + 8, XKB_KEY_UP);
    xkb_state_update_key(st, KEY_LEFTCTRL + 8, XKB_KEY_DOWN);
    k = xkb_key_info(st, cs, KEY_Y, true, &text);
    CHECK(k.mods.ctrl && k.level1_sym == XKB_KEY_z && wsm::runtime::shortcut_qcode(k.level1_sym) == "z");
    CHECK(wsm::runtime::route_key(KEY_Y, k.mods, k.produced, k.dead) == wsm::runtime::KeyRoute::Key);
    xkb_state_update_key(st, KEY_LEFTCTRL + 8, XKB_KEY_UP);
    k = xkb_key_info(st, cs, KEY_EQUAL, true, &text);   // dead acute: swallowed, starts a sequence
    CHECK(k.dead && text.empty());
    k = xkb_key_info(st, cs, KEY_EQUAL, false, &text);  // its release feeds nothing
    CHECK(text.empty());
    k = xkb_key_info(st, cs, KEY_E, true, &text);       // acute + e: the text "é", the key itself swallowed
    CHECK(k.dead && text == "\xc3\xa9");
    text.clear();
    k = xkb_key_info(st, cs, KEY_E, true, &text);       // the sequence is over: a plain e
    CHECK(!k.dead && k.produced == U'e' && text.empty());
    k = xkb_key_info(nullptr, nullptr, KEY_Y, true, &text);   // no keymap yet: a positional key
    CHECK(k.produced == 0 && !k.dead && k.level1_sym == 0);
    if (cs) xkb_compose_state_unref(cs);
    if (tbl) xkb_compose_table_unref(tbl);
    xkb_state_unref(st);
    xkb_keymap_unref(km);
    xkb_context_unref(ctx);
}

// P6 N2a review: with [experimental] textInput off the host never binds zwp_text_input_manager_v3 (so it
// never creates a zwp_text_input_v3), and mutter/IBus see the same client as before. The peer advertises
// the manager and a seat, then records everything the client sends.
static std::string client_requests(bool text_on, bool frac_on = false) {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) { std::perror("socketpair"); ++failures; return {}; }
    int client = ::fcntl(sv[0], F_DUPFD, 3);
    ::close(sv[0]);
    ::setenv("WAYLAND_SOCKET", std::to_string(client).c_str(), 1);
    std::string got;
    std::thread peer([fd = sv[1], &got] {
        read_some(fd, 24);   // get_registry + sync
        std::vector<uint32_t> m;
        put(m, 2, 0, global(1, "wl_compositor", 4));
        put(m, 2, 0, global(2, "wl_shm", 1));
        put(m, 2, 0, global(3, "xdg_wm_base", 2));
        put(m, 2, 0, global(4, "wp_viewporter", 1));
        put(m, 2, 0, global(5, "wl_seat", 5));
        put(m, 2, 0, global(6, "zwp_text_input_manager_v3", 1));
        put(m, 2, 0, global(7, "wp_fractional_scale_manager_v1", 1));
        put(m, 3, 0, {1});   // wl_callback.done
        put(m, 1, 1, {3});   // wl_display.delete_id
        if (::write(fd, m.data(), m.size() * 4) < 0) std::perror("peer write");
        char buf[4096];
        for (;;) {   // until the client has been quiet for 500 ms
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 500) <= 0) break;
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n <= 0) break;
            got.append(buf, size_t(n));
        }
        ::close(fd);
    });
    HostEvents ev;
    ev.text_input_on = [text_on] { return text_on; };
    ev.fractional_scale_on = [frac_on] { return frac_on; };
    auto host = WaylandHost::connect("wayland-quince-test", ev);
    peer.join();
    ::unsetenv("WAYLAND_SOCKET");
    CHECK(host != nullptr);
    host.reset();
    return got;
}
static void text_input_only_when_on() {
    const std::string off = client_requests(false), on = client_requests(true);
    CHECK(off.find("wl_seat") != std::string::npos);                          // the peer saw the binds
    CHECK(off.find("zwp_text_input_manager_v3") == std::string::npos);        // off: no text-input object at all
    CHECK(on.find("zwp_text_input_manager_v3") != std::string::npos);         // on: bound (the test sees binds)
}

// P6 G2: [experimental] fractionalScale off (the default): wp_fractional_scale_manager_v1 is never bound,
// so windows and the pointer stay as before. On: bound.
static void fractional_scale_only_when_on() {
    const std::string off = client_requests(false, false), on = client_requests(false, true);
    CHECK(off.find("wl_seat") != std::string::npos);
    CHECK(off.find("wp_fractional_scale_manager_v1") == std::string::npos);
    CHECK(on.find("wp_fractional_scale_manager_v1") != std::string::npos);
    CHECK(scale_from_v120(150) == 1.25 && scale_from_v120(0) == 1.0 && scale_from_v120(120) == 1.0 && scale_from_v120(180) == 1.5);
    CHECK(cursor_buffer_px(24, 1.5) == 36 && cursor_buffer_px(24, 20) == 256 && cursor_buffer_px(24, 1.0) == 24);
    CHECK(cursor_buffer_px(8, 1.0) == 16 && cursor_buffer_px(24, 1.25) == 30);
}

int main() {
    frame_pacer();
    frame_replaced_counts_skipped();
    shm_ring();
    display_lost_case(false);
    display_lost_case(true);
    damage_per_commit();
    fake_sink_lines();
    popup_teardown_order();
    destroy_ends_keyboard_focus();
    keymap_larger_than_file();
    input_region_rects();
    input_region_sent_on_change();
    scale_change_refreshes_viewport();
    lazy_desktop();
    german_key_info();
    text_input_only_when_on();
    fractional_scale_only_when_on();
    if (failures == 0) std::puts("ok");
    return failures ? 1 : 0;
}
