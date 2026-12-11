// PortForwarder (P2 E2) with an injected Spawn: the "ssh" children are /bin/sleep processes, and
// the watcher's output is a pipe this test writes to. No guest is contacted; the only ports bound
// are the test's own loopback listeners for the host-port checks.
#include "wsm/child_processes.hpp"
#include "wsm/port_forward.hpp"
#include "wsm/port_forwarder.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/ssh_port.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::GuestSsh;
using wsm::runtime::PortForwarder;
using Argv = std::vector<std::string>;
using namespace std::chrono_literals;

namespace {

struct Spawned { Argv argv; pid_t pid; std::thread::id tid; };

std::mutex mu;
std::vector<Spawned> spawned;
int watcher_write = -1;   // the test's end of the current watcher's stdout

pid_t spawn_fake(const Argv& argv, int* stdout_read) {
    const pid_t pid = wsm::runtime::spawn_owned({"/bin/sleep", "60"});
    if (pid <= 0) return -1;
    std::lock_guard<std::mutex> l(mu);
    if (stdout_read) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0) return -1;
        *stdout_read = fds[0];
        if (watcher_write >= 0) close(watcher_write);
        watcher_write = fds[1];
    }
    spawned.push_back({argv, pid, std::this_thread::get_id()});
    return pid;
}

void feed(const std::string& text) {
    std::lock_guard<std::mutex> l(mu);
    if (write(watcher_write, text.data(), text.size()) < 0) {}
}

bool has(const Argv& a, const std::string& s) { return std::find(a.begin(), a.end(), s) != a.end(); }

std::vector<Spawned> filtered(bool forward) {
    std::lock_guard<std::mutex> l(mu);
    std::vector<Spawned> out;
    for (const auto& s : spawned) if (has(s.argv, "-N") == forward) out.push_back(s);
    return out;
}
std::vector<Spawned> forwards() { return filtered(true); }
std::vector<Spawned> watchers() { return filtered(false); }

bool eventually(const std::function<bool()>& f, int ms = 5000) {
    for (int i = 0; i < ms / 20; ++i) { if (f()) return true; std::this_thread::sleep_for(20ms); }
    return f();
}

// Killed and reaped by the forwarder: the pid no longer exists.
bool gone(pid_t pid) { return eventually([pid] { return kill(pid, 0) != 0; }, 3000); }

// A listener on 127.0.0.1 or [::1] (port 0: any); returns the fd, or -1 when the family is absent.
int listen_on(bool v6, uint16_t& port) {
    const int s = socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    sockaddr_storage ss{};
    socklen_t len;
    if (v6) {
        auto* a = reinterpret_cast<sockaddr_in6*>(&ss);
        const int one = 1;
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
        a->sin6_family = AF_INET6;
        a->sin6_addr = in6addr_loopback;
        a->sin6_port = htons(port);
        len = sizeof *a;
    } else {
        auto* a = reinterpret_cast<sockaddr_in*>(&ss);
        a->sin_family = AF_INET;
        a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a->sin_port = htons(port);
        len = sizeof *a;
    }
    if (bind(s, reinterpret_cast<sockaddr*>(&ss), len) != 0 || listen(s, 1) != 0) { close(s); return -1; }
    getsockname(s, reinterpret_cast<sockaddr*>(&ss), &len);
    port = ntohs(v6 ? reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port : reinterpret_cast<sockaddr_in*>(&ss)->sin_port);
    return s;
}

GuestSsh test_guest() {
    const char* tmp = std::getenv("TMPDIR");
    const std::filesystem::path dir = std::filesystem::path(tmp ? tmp : ".") / "port-forwarder-test";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "known_hosts") << wsm::product::kGuestHostKeyAlias << " ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest\n";
    GuestSsh g;
    g.ssh_exe = "/usr/bin/ssh";
    g.key = dir / "id";
    g.known_hosts = dir / "known_hosts";
    return g;
}

} // namespace

static int run() {
    const GuestSsh g = test_guest();
    std::atomic<bool> connected{false};
    std::atomic<bool> port_free{true};
    wsm::runtime::WsmacConfig cfg;
    cfg.network_exclude_ports = {5173, 5432};
    // B-5: a manual TCP rule owns host port 3001, so localhost forwarding leaves it alone.
    cfg.port_rules = {{false, 3001, 80, false}};
    std::vector<std::string> log;
    std::mutex log_mu;
    const auto logged = [&](const std::string& s) {
        std::lock_guard<std::mutex> l(log_mu);
        return std::find(log.begin(), log.end(), s) != log.end();
    };
    const auto log_count = [&](const std::string& sub) {
        std::lock_guard<std::mutex> l(log_mu);
        return std::count_if(log.begin(), log.end(), [&](const std::string& s) { return s.find(sub) != std::string::npos; });
    };

    PortForwarder f([&] { return std::optional<GuestSsh>(g); }, spawn_fake, [&] { return connected.load(); },
                    [&] { return cfg; },
                    [&](const std::string& s) { std::lock_guard<std::mutex> l(log_mu); log.push_back(s); },
                    [&](uint16_t) { return port_free.load(); });
    // B3 carry: quinced's idle decision, with extra_busy wired as in wsmd.cpp.
    const auto idle = [&] {
        return wsm::runtime::runtime_idle_ready(true, true, 0, wsm::runtime::runtime_busy(false, false, false, [&] { return f.active(); }),
                                                900000, 900000);
    };
    f.start();

    // I15: a connect seen from another, short-lived thread still spawns only on the loop thread.
    std::this_thread::sleep_for(300ms);
    std::thread::id edge_tid;
    std::thread edge([&] { edge_tid = std::this_thread::get_id(); connected = true; });
    edge.join();

    // The watcher: ssh -T ... -- wsm@127.0.0.1 <port_watch_command()>.
    CHECK(eventually([] { return watchers().size() == 1; }));
    const Argv watcher = watchers()[0].argv;
    CHECK(has(watcher, "-T") && !has(watcher, "-N") && has(watcher, "BatchMode=yes"));
    CHECK(has(watcher, "StrictHostKeyChecking=yes"));   // S1 (E2 minor): never accept-new
    CHECK(watcher.back() == wsm::runtime::port_watch_command());

    // P 3000: exactly one forward, bound to 127.0.0.1 only. 22 is never forwarded, 5173 is
    // excluded, 3001 belongs to a manual rule.
    CHECK(idle());
    feed("noise\nP 22 3000 3001 5173\n");
    CHECK(eventually([] { return forwards().size() == 1; }));
    std::this_thread::sleep_for(300ms);
    CHECK(forwards().size() == 1);
    const auto fw = forwards()[0];
    CHECK(has(fw.argv, "-F") && has(fw.argv, "/dev/null") && has(fw.argv, "-L"));
    CHECK(has(fw.argv, "127.0.0.1:3000:localhost:3000") && has(fw.argv, "ExitOnForwardFailure=yes"));
    CHECK(has(fw.argv, "StrictHostKeyChecking=yes"));
    CHECK(fw.argv[fw.argv.size() - 1] == "wsm@127.0.0.1" && fw.argv[fw.argv.size() - 2] == "--");
    CHECK(f.forwarded() == std::vector<uint16_t>{3000} && f.active());
    CHECK(!idle());                                  // an active forward holds off the idle pause
    feed("P 3000 3001 5173\n");                      // same report: nothing new
    std::this_thread::sleep_for(300ms);
    CHECK(forwards().size() == 1);

    // P: the forward stops (SIGTERM, reaped).
    feed("P\n");
    CHECK(gone(fw.pid));
    CHECK(eventually([&] { return f.forwarded().empty() && !f.active(); }));
    CHECK(idle());

    // Review Focus 4: reserved host ports are never forwarded, even when free.
    feed("P 17621 17622 2422 54300 17521 17421 80\n");
    CHECK(eventually([&] { return logged("skip 17621: reserved"); }));
    for (const char* p : {"17622", "2422", "54300", "17521", "17421", "80"})
        CHECK(eventually([&] { return logged(std::string("skip ") + p + ": reserved"); }));
    // excludePorts: skipped silently.
    feed("P 5432\n");
    std::this_thread::sleep_for(300ms);
    CHECK(forwards().size() == 1 && log_count("5432") == 0);

    // A host port in use is skipped and logged.
    port_free = false;
    feed("P 4000\n");
    CHECK(eventually([&] { return logged("skip 4000: host port in use"); }));
    CHECK(forwards().size() == 1 && f.forwarded().empty());
    port_free = true;

    // Disconnect kills the forwards and the watcher; reconnect starts a new watcher.
    feed("P 4000 8080\n");
    CHECK(eventually([] { return forwards().size() == 3; }));
    connected = false;
    for (const auto& s : forwards()) CHECK(gone(s.pid));
    CHECK(gone(watchers()[0].pid));
    CHECK(eventually([&] { return f.forwarded().empty(); }));
    connected = true;
    CHECK(eventually([] { return watchers().size() == 2; }));

    // 100 ports (10000..10099, none reserved or excluded): at most 4 new forwards per report, never more than 64 in total (L-204).
    std::string many = "P";
    for (int p = 10000; p < 10100; ++p) many += " " + std::to_string(p);
    many += "\n";
    const size_t base = forwards().size();
    for (size_t i = 1; i <= 20; ++i) {
        feed(many);
        const size_t want = std::min<size_t>(4 * i, PortForwarder::kMaxForwards);
        CHECK(eventually([&] { return f.forwarded().size() == want; }));
        std::this_thread::sleep_for(100ms);
        CHECK(f.forwarded().size() == want && forwards().size() - base == want);
    }
    CHECK(eventually([&] { return log_count(": limit") == 100 - static_cast<long>(PortForwarder::kMaxForwards); }));
    feed(many);                                      // the same report again: no new lines, no new children
    std::this_thread::sleep_for(300ms);
    CHECK(log_count(": limit") == 100 - static_cast<long>(PortForwarder::kMaxForwards));
    CHECK(f.forwarded().size() == PortForwarder::kMaxForwards && forwards().size() - base == PortForwarder::kMaxForwards);

    // S1 (E2 minor): a report of more than 1024 ports is dropped whole (no quadratic diff, no
    // line per port), logged once; the forwards stay.
    std::string flood = "P";
    for (int p = 20000; p <= 20000 + static_cast<int>(PortForwarder::kMaxReportPorts); ++p) flood += " " + std::to_string(p);
    feed(flood + "\n" + flood + "\n");
    CHECK(eventually([&] { return log_count("over 1024") == 1; }));
    std::this_thread::sleep_for(300ms);
    CHECK(log_count("over 1024") == 1 && log_count("2000") == 0);
    CHECK(f.forwarded().size() == PortForwarder::kMaxForwards && forwards().size() - base == PortForwarder::kMaxForwards);

    // stop() kills and reaps everything and returns in under 2 s.
    const auto t0 = std::chrono::steady_clock::now();
    f.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    std::lock_guard<std::mutex> l(mu);
    for (const auto& s : spawned) CHECK(kill(s.pid, 0) != 0);
    // Review Focus 4: nothing binds a wildcard address (the watcher's remote shell loop, whose sed
    // pattern has ".*:", is not an ssh option); I15: one spawning thread, the loop's.
    for (const auto& s : spawned)
        for (const auto& a : s.argv) CHECK(a == wsm::runtime::port_watch_command() || (a.find("0.0.0.0") == std::string::npos && a.find("*:") == std::string::npos));
    for (const auto& s : spawned)
        CHECK(s.tid == spawned[0].tid && s.tid != std::this_thread::get_id() && s.tid != edge_tid);
    return 0;
}

// The real port check (P1's tcp_port_free, the default port_free): busy when the port is bound on
// 127.0.0.1, and busy when it is bound only on [::1] (L-214).
static int host_ports() {
    uint16_t p4 = 0;
    int s4 = -1;
    for (int i = 0; i < 20 && (s4 < 0 || wsm::runtime::reserved_port(p4)); ++i) {   // an ephemeral port can be reserved
        if (s4 >= 0) close(s4);
        p4 = 0;
        s4 = listen_on(false, p4);
    }
    CHECK(s4 >= 0 && !wsm::runtime::reserved_port(p4));
    CHECK(!wsm::runtime::tcp_port_free(p4));
    uint16_t p6 = 0;
    const int s6 = listen_on(true, p6);
    if (s6 >= 0) {
        CHECK(!wsm::runtime::tcp_port_free(p6));
        close(s6);
    } else {
        std::cout << "note: no IPv6 loopback, the [::1] case is skipped\n";
    }

    // The default port_free is that check: a reported port bound on the host is skipped.
    const size_t before = forwards().size(), w = watchers().size();
    std::vector<std::string> log;
    std::mutex log_mu;
    {
        wsm::runtime::WsmacConfig cfg;
        PortForwarder f([] { return std::optional<GuestSsh>(test_guest()); }, spawn_fake, [] { return true; },
                        [&] { return cfg; },
                        [&](const std::string& s) { std::lock_guard<std::mutex> l(log_mu); log.push_back(s); });
        f.start();
        CHECK(eventually([&] { return watchers().size() == w + 1; }));
        feed("P " + std::to_string(p4) + "\n");
        const std::string want = "skip " + std::to_string(p4) + ": host port in use";
        CHECK(eventually([&] { std::lock_guard<std::mutex> l(log_mu); return std::find(log.begin(), log.end(), want) != log.end(); }));
    }
    CHECK(forwards().size() == before);
    close(s4);
    return 0;
}

// With P1's real spawn_owned_ssh (sleep in place of ssh), stop() leaves no child behind.
static int real_spawn() {
    std::atomic<pid_t> child{-1};
    wsm::runtime::WsmacConfig cfg;
    PortForwarder f([] { return std::optional<GuestSsh>(test_guest()); },
                    [&](const Argv&, int* out) {
                        const pid_t p = wsm::runtime::spawn_owned_ssh({"/bin/sleep", "30"}, out);
                        child = p;
                        return p;
                    },
                    [] { return true; }, [&] { return cfg; }, [](const std::string&) {}, [](uint16_t) { return true; });
    f.start();
    CHECK(eventually([&] { return child.load() > 0; }));
    CHECK(kill(child.load(), 0) == 0);
    const auto t0 = std::chrono::steady_clock::now();
    f.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    CHECK(kill(child.load(), 0) != 0);
    return 0;
}

// network.localhostForwarding = false: no watcher at all.
static int forwarding_off() {
    wsm::runtime::WsmacConfig off;
    off.network_localhost_forwarding = false;
    size_t before;
    { std::lock_guard<std::mutex> l(mu); before = spawned.size(); }
    {
        PortForwarder f([] { return std::optional<GuestSsh>(test_guest()); }, spawn_fake, [] { return true; },
                        [&] { return off; }, [](const std::string&) {}, [](uint16_t) { return true; });
        f.start();
        std::this_thread::sleep_for(800ms);
    }
    std::lock_guard<std::mutex> l(mu);
    CHECK(spawned.size() == before);
    return 0;
}

int main() {
    signal(SIGPIPE, SIG_IGN);   // feed() after the forwarder closed its end
    int rc = run();
    if (rc == 0) rc = host_ports();
    if (rc == 0) rc = real_spawn();
    if (rc == 0) rc = forwarding_off();
    if (rc == 0) std::cout << "wsmac_port_forwarder_tests passed\n";
    return rc;
}
