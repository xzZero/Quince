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
    fake_sink_lines();
    if (failures == 0) std::puts("ok");
    return failures ? 1 : 0;
}
