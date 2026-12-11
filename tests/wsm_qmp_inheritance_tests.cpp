#include "wsm/child_processes.hpp"
#include "wsm/qmp_unix.hpp"
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono;
static std::atomic<int> failures{0};   // the serve() thread can fail too
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL line " << __LINE__ << ": " #c "\n"; ++failures; } } while (0)

static bool line(int s) { char c; while (recv(s, &c, 1, 0) == 1) if (c == '\n') return true; return false; }
static void reply(int s, const char* t) { send(s, t, std::strlen(t), MSG_NOSIGNAL); }

static int listen_at(const fs::path& path) {
    sockaddr_un a{}; a.sun_family = AF_UNIX;
    if (path.native().size() >= sizeof a.sun_path) return -1;
    fs::create_directories(path.parent_path());
    fs::remove(path);
    std::memcpy(a.sun_path, path.c_str(), path.native().size() + 1);
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (l < 0 || bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(l, 1)) return -1;
    return l;
}

// Greeting, capabilities, then one command; `hold` runs while the client's connection is open.
template <class F> static std::thread serve(int l, F hold) {
    return std::thread([l, hold] {
        // A client that dials another path must fail the test, not hang it (CI has a 20-min job cap).
        pollfd pf{l, POLLIN, 0};
        if (poll(&pf, 1, 5000) != 1) { std::cerr << "FAIL: no client reached the listener in 5 s\n"; ++failures; return; }
        int c = accept4(l, nullptr, nullptr, SOCK_CLOEXEC);
        timeval to{3, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
        reply(c, "{\"QMP\":{}}\n");
        if (!line(c)) { close(c); return; }
        reply(c, "{\"return\":{}}\n");
        if (line(c)) reply(c, "{\"return\":{}}\n");
        hold(c);
        close(c);
    });
}

static std::string fd_listing(bool owned) {
    const char* cmd = "ls -l /proc/self/fd </dev/null 2>&1";   // 0-2 are the harness's, not ours
    std::string out; char buf[512]; size_t n;
    if (owned) {
        int rd = -1;
        wsm::runtime::SpawnOptions o; o.stdout_read = &rd;
        pid_t p = wsm::runtime::spawn_owned({"/bin/sh", "-c", cmd}, o);
        if (p <= 0) return "spawn failed";
        while ((n = read(rd, buf, sizeof buf)) > 0) out.append(buf, n);
        close(rd);
        wsm::runtime::wait_owned(p, 5s);
    } else {   // plain fork+exec: only SOCK_CLOEXEC keeps the socket out of the child
        FILE* f = popen(cmd, "r");
        while (f && (n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        if (f) pclose(f);
    }
    return out;
}

int main() {
    const fs::path tmp = fs::temp_directory_path();
    const std::string tag = std::to_string(getpid());
    const std::string req = "{\"execute\":\"query-status\"}";

    // 1. A persistent session's open socket is not inherited.
    for (bool owned : {true, false}) {
        const fs::path path = tmp / ("qmp-inherit-" + tag + ".sock");
        int l = listen_at(path);
        CHECK(l >= 0);
        std::string listing;
        auto t = serve(l, [&](int c) { listing = fd_listing(owned); (void)c; });
        wsm::core::QmpSession s(path.string(), (tmp / ("qmp-nofallback-" + tag)).string());   // never the real VM socket
        std::string resp;
        CHECK(s.execute(req, resp));
        t.join();   // the listing was taken while the session's socket was open
        CHECK(!listing.empty() && listing != "spawn failed");
        if (listing.find("socket:") != std::string::npos) std::cerr << listing;
        CHECK(listing.find("socket:") == std::string::npos);
        s.close(); close(l); fs::remove(path);
    }

    // 2. A path of 108 bytes does not fit sun_path: connect fails fast, no truncation.
    {
        std::string longp = (tmp / "x").string();
        longp.append(108 - longp.size(), 'y');
        auto t0 = steady_clock::now();
        std::string resp;
        CHECK(!wsm::core::QmpUnixClient(longp).execute(req, resp, 100));
        CHECK(steady_clock::now() - t0 < 1000ms);   // generous: a slow CI box is not a truncation bug
    }

    // 3. The default path follows QUINCE_ROOT and reims-ctl's 100-byte rule.
    const fs::path root = tmp / ("qr-" + tag);
    setenv("QUINCE_ROOT", root.c_str(), 1);
    const std::string suffix = "/runtime/reims-ctl/vms/quince-default/qmp.sock";
    auto probe = [&](const fs::path& at) {
        int l = listen_at(at);
        CHECK(l >= 0);
        auto t = serve(l, [](int) {});
        std::string resp;
        CHECK(wsm::core::QmpUnixClient{}.execute(req, resp));
        t.join(); close(l); fs::remove(at);
    };
    // The 100-byte rule needs a short sandbox base; a long CI checkout path cannot hold a <100 own path.
    if ((root.string() + suffix).size() >= 100) {
        std::cout << "SKIP default-path probes: TMPDIR is too long (" << root.string().size() << " bytes) for a <100-byte own path\n";
        return failures ? 1 : 0;
    }
    probe(root.string() + suffix);
    fs::remove_all(root);

    std::string padded = root.string() + "-";
    padded.append(100 - padded.size() - suffix.size(), 'p');   // own path is exactly 100 bytes
    setenv("QUINCE_ROOT", padded.c_str(), 1);
    CHECK((padded + suffix).size() == 100);
    probe(fs::path(std::getenv("XDG_RUNTIME_DIR")) / "reims-ctl/quince-default.qmp");

    if (!failures) std::cout << "QMP sockets are close-on-exec, long paths fail, default path follows reims-ctl.\n";
    return failures ? 1 : 0;
}
