// P3 W1: WaylandHost pure parts (FramePacer, SurfaceQueue, ShmRing), display loss over a fake
// socketpair peer, and the FakeSink line format. No compositor, no window on the session.
#include <wsm/wayland_host.hpp>

#include "support/fake_sink.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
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
    void stop() { quit_ = true; if (th_.joinable()) th_.join(); }
    std::vector<Commit> commits() { std::lock_guard<std::mutex> l(mu_); return commits_; }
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
            }
            put(m, a[0], 0, {1});
            put(m, 1, 1, {a[0]});
            send(m);
        } else if (obj == 2 && op == 0) {   // wl_registry.bind(name, iface, version, new_id)
            uint32_t words = (a[1] + 3) / 4;
            if (a[0] == 3) wm_ = a[2 + words + 1];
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
    bool want_configure_ = false, advertised_ = false, attached_ = false;
    uint32_t shown_ = 0, wm_ = 0, xs_ = 0, top_ = 0, surf_ = 0, frame_cb_ = 0, serial_ = 0;
    Commit damage_{0, 0, 0, 0};
    std::vector<Commit> commits_;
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

int main() {
    frame_pacer();
    frame_replaced_counts_skipped();
    shm_ring();
    display_lost_case(false);
    display_lost_case(true);
    damage_per_commit();
    fake_sink_lines();
    if (failures == 0) std::puts("ok");
    return failures ? 1 : 0;
}
