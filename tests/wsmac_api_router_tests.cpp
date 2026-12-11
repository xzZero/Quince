// ApiRouter security gates (TD-01, TD-40): Host/Origin checks, bearer auth, JSON-only POST,
// exclusive lock, per-route timeout and the exception boundary.
#include "wsm/api_router.hpp"

#include "wsm/process_identity.hpp"
#include "wsm/tcp_owner.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using Headers = std::map<std::string, std::string>;
using std::chrono::steady_clock;
using namespace std::chrono_literals;
using wsm::http::HttpRequest;
using wsm::http::HttpResponse;

static HttpRequest req(std::string method, std::string path, Headers headers, std::string body = {}) {
    HttpRequest r;
    r.method = std::move(method);
    r.path = std::move(path);
    r.headers = std::move(headers);
    r.body = std::move(body);
    return r;
}

// Merges header maps; the right side wins.
static Headers with(Headers a, const Headers& b) {
    for (const auto& [k, v] : b) a[k] = v;
    return a;
}

int main() {
    using wsm::http::json_response;
    wsm::http::ApiRouter r("tok", 17621);
    r.add({"GET", "/", [](const HttpRequest&, const nlohmann::json&) { return HttpResponse{200, "home", "text/html"}; },
           10000ms, false, true});
    r.add({"GET", "/api/echo", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); }});
    r.add({"POST", "/api/echo", [](const HttpRequest&, const nlohmann::json& body) { return json_response(200, body); }});
    r.add({"POST", "/api/throw-json", [](const HttpRequest&, const nlohmann::json& body) {
        return json_response(200, {{"n", body.at("missing").get<int>()}});
    }});
    r.add({"POST", "/api/throw", [](const HttpRequest&, const nlohmann::json&) -> HttpResponse {
        throw std::runtime_error("secret detail");
    }});
    r.add({"GET", "/api/slow", [](const HttpRequest&, const nlohmann::json&) {
        std::this_thread::sleep_for(2000ms);
        return json_response(200, {{"ok", true}});
    }, 100ms, false});
    r.add({"GET", "/api/hold", [](const HttpRequest&, const nlohmann::json&) {
        std::this_thread::sleep_for(1000ms);
        return json_response(200, {{"ok", true}});
    }, 3000ms});
    r.add({"GET", "/api/quick", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); },
           100ms});
    r.add({"GET", "/ui/*", [](const HttpRequest& q, const nlohmann::json&) { return HttpResponse{200, q.path, "text/plain"}; },
           10000ms, false, true});

    const Headers H = {{"host", "127.0.0.1:17621"}, {"authorization", "Bearer tok"}};
    const Headers json_ct = {{"content-type", "application/json; charset=utf-8"}};

    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "10.0.2.2:17621"}, {"authorization", "Bearer tok"}})).status == 403); // host_from_guest_rejected
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "evil.example:17621"}, {"authorization", "Bearer tok"}})).status == 403); // DNS rebinding
    CHECK(r.dispatch(req("GET", "/api/echo", {{"authorization", "Bearer tok"}})).status == 403);                              // no Host
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17621"}, {"origin", "http://evil.example"}, {"authorization", "Bearer tok"}})).status == 403);
    CHECK(r.dispatch(req("GET", "/api/echo", with(H, {{"origin", "http://127.0.0.1:17621"}}))).status == 200);
    CHECK(r.dispatch(req("GET", "/api/echo", with(H, {{"host", "LOCALHOST:17621"}}))).status == 200);
    auto noauth = r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17621"}}));
    CHECK(noauth.status == 401);
    bool has_www_auth = false;
    for (const auto& [k, v] : noauth.headers) has_www_auth |= k == "WWW-Authenticate" && v == "Bearer";
    CHECK(has_www_auth);
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17621"}, {"authorization", "Bearer tok2"}})).status == 401);
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17621"}, {"authorization", "Bearer to"}})).status == 401);
    CHECK(r.dispatch(req("GET", "/", {{"host", "localhost:17621"}})).status == 200);       // public
    CHECK(r.dispatch(req("GET", "/ui/app.js", {{"host", "localhost:17621"}})).body == "/ui/app.js"); // public prefix
    CHECK(r.dispatch(req("OPTIONS", "/api/echo", H)).status == 405);
    CHECK(r.dispatch(req("GET", "/api/nope", H)).status == 404);
    CHECK(r.dispatch(req("DELETE", "/api/echo", H)).status == 405);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, {{"content-type", "text/plain"}}), "{}")).status == 415);   // CSRF form/text POST
    CHECK(r.dispatch(req("POST", "/api/echo", H, "{}")).status == 415);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "not json")).status == 400);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "[1]")).status == 400);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "")).status == 400);
    auto u = r.dispatch(req("POST", "/api/echo", with(H, json_ct), R"({"path":"/home/zo\u00eb/a b.dmg"})"));   // utf8_body_roundtrip
    CHECK(u.status == 200 && nlohmann::json::parse(u.body).at("path") == "/home/zo\xC3\xAB/a b.dmg");
    CHECK(r.dispatch(req("POST", "/api/throw-json", with(H, json_ct), "{}")).status == 400);
    auto t = r.dispatch(req("POST", "/api/throw", with(H, json_ct), "{}"));
    CHECK(t.status == 500 && t.body.find("secret detail") == std::string::npos);
    auto t0 = steady_clock::now();
    CHECK(r.dispatch(req("GET", "/api/slow", H)).status == 504);
    CHECK(steady_clock::now() - t0 < 1s);
    std::thread holder([&] { r.dispatch(req("GET", "/api/hold", H)); });
    std::this_thread::sleep_for(200ms);
    CHECK(r.dispatch(req("GET", "/api/quick", H)).status == 503);                          // exclusive busy
    holder.join();
    CHECK(r.dispatch(req("GET", "/api/quick", H)).status == 200);                          // lock released
    for (auto* resp : {&noauth, &t, &u}) CHECK(wsm::http::serialize_response(*resp).find("Access-Control") == std::string::npos);
    std::this_thread::sleep_for(2500ms);   // let the detached slow handler finish before the router goes out of scope

    // Stuck-thread cap: 8 abandoned handlers, then 503 without starting a ninth.
    wsm::http::ApiRouter stuck("tok", 17621);
    stuck.add({"GET", "/api/stuck", [](const HttpRequest&, const nlohmann::json&) {
        std::this_thread::sleep_for(1500ms);
        return json_response(200, {{"ok", true}});
    }, 20ms, false});
    wsm::http::Route health{"GET", "/api/health", [](const HttpRequest&, const nlohmann::json&) {
        return json_response(200, {{"ok", true}});
    }, 1000ms, false};
    health.ignores_stuck_cap = true;   // review item 11: health and setup/cancel still answer
    stuck.add(health);
    for (int i = 0; i < 8; ++i) CHECK(stuck.dispatch(req("GET", "/api/stuck", H)).status == 504);
    auto capped = stuck.dispatch(req("GET", "/api/stuck", H));
    CHECK(capped.status == 503 && capped.body.find("Too many stuck requests.") != std::string::npos);
    CHECK(stuck.dispatch(req("GET", "/api/health", H)).status == 200);
    std::this_thread::sleep_for(2500ms);
    CHECK(stuck.dispatch(req("GET", "/api/stuck", H)).status == 504);                       // slots freed
    std::this_thread::sleep_for(2000ms);

    // L-102: a timed-out exclusive handler keeps the exclusive slot until it returns. Other
    // exclusive requests get a fast 503 and never run beside it; shared routes still run.
    wsm::http::ApiRouter excl("tok", 17621);
    std::atomic<int> ran{0};
    excl.add({"GET", "/api/reims-create", [](const HttpRequest&, const nlohmann::json&) {
        std::this_thread::sleep_for(1500ms);
        return json_response(200, {{"ok", true}});
    }, 100ms});
    excl.add({"GET", "/api/reims-delete", [&ran](const HttpRequest&, const nlohmann::json&) {
        ++ran;
        return json_response(200, {{"ok", true}});
    }, 1000ms});
    excl.add({"GET", "/api/status", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); },
              1000ms, false});
    CHECK(excl.dispatch(req("GET", "/api/reims-create", H)).status == 504);
    auto t1 = steady_clock::now();
    auto busy = excl.dispatch(req("GET", "/api/reims-delete", H));
    CHECK(busy.status == 503 && nlohmann::json::parse(busy.body).at("error") == "Busy, try again.");
    CHECK(steady_clock::now() - t1 < 200ms && ran == 0);                                    // fast, did not run
    CHECK(excl.dispatch(req("GET", "/api/status", H)).status == 200);                        // shared route unaffected
    std::this_thread::sleep_for(1600ms);                                                                              // stuck handler returns
    CHECK(excl.dispatch(req("GET", "/api/reims-delete", H)).status == 200 && ran == 1);

    // H5: the guest is known by its connection's owner (QEMU's slirp), not by the Host header
    // it controls. Guest connections reach only routes marked guest_reachable.
    wsm::http::ApiRouter g("tok", 17621);
    bool guest = true;
    g.set_guest_detector([&guest](const HttpRequest&) { return guest; });
    g.add({"GET", "/api/echo", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); }});
    g.add({"GET", "/", [](const HttpRequest&, const nlohmann::json&) { return HttpResponse{200, "home", "text/html"}; },
           10000ms, false, true});
    wsm::http::Route interop{"GET", "/api/interop", [](const HttpRequest&, const nlohmann::json&) {
        return json_response(200, {{"ok", true}});
    }};
    interop.guest_reachable = true;
    g.add(interop);
    const Headers guest_host = {{"host", "10.0.2.2:17621"}, {"authorization", "Bearer tok"}};
    CHECK(g.dispatch(req("GET", "/api/echo", H)).status == 403);                 // loopback Host, valid token
    CHECK(g.dispatch(req("GET", "/", {{"host", "127.0.0.1:17621"}})).status == 403);   // public route too
    CHECK(g.dispatch(req("GET", "/api/nope", H)).status == 403);
    CHECK(g.dispatch(req("GET", "/api/interop", guest_host)).status == 200);
    CHECK(g.dispatch(req("GET", "/api/interop", {{"host", "10.0.2.2:17621"}})).status == 401);   // still needs a token
    guest = false;
    CHECK(g.dispatch(req("GET", "/api/echo", H)).status == 200);
    CHECK(g.dispatch(req("GET", "/api/interop", guest_host)).status == 403);     // host_from_guest_rejected
    CHECK(wsm::http::is_qemu_image("/usr/bin/qemu-system-x86_64"));
    CHECK(wsm::http::is_qemu_image("/opt/qemu/bin/qemu-system-aarch64"));
    CHECK(!wsm::http::is_qemu_image("QEMU-system-x86_64"));                       // case-sensitive
    CHECK(!wsm::http::is_qemu_image("/usr/bin/sshd") && !wsm::http::is_qemu_image("/qemu-system/ssh"));
    CHECK(!wsm::http::is_qemu_image(""));
    HttpRequest in_process;                                                       // no socket: peer_port 0
    CHECK(!wsm::http::peer_is_guest(in_process));
    in_process.peer_port = 1; in_process.local_port = 1;                          // no such connection
    CHECK(wsm::http::peer_is_guest(in_process));                                  // peer_is_guest_unknown_owner: fail closed

    // peer_is_guest_real_owner: a loopback connection this process owns is the host.
    {
        const int l = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), c = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in a{}, me{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t n = sizeof a;
        CHECK(l >= 0 && c >= 0 && bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && listen(l, 1) == 0);
        CHECK(getsockname(l, reinterpret_cast<sockaddr*>(&a), &n) == 0);
        CHECK(connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        n = sizeof me;
        CHECK(getsockname(c, reinterpret_cast<sockaddr*>(&me), &n) == 0);
        const int s = accept(l, nullptr, nullptr);
        HttpRequest real;
        real.peer_port = ntohs(me.sin_port);
        real.local_port = ntohs(a.sin_port);
        CHECK(s >= 0 && !wsm::http::peer_is_guest(real));
        close(s); close(c); close(l);
    }

    // peer_is_guest_qemu_owner: socket ownership from a fake /proc.
    namespace fs = std::filesystem;
    const fs::path fake = fs::temp_directory_path() / ("api-router-proc-" + std::to_string(getpid()));
    fs::remove_all(fake);
    struct RemoveTree { fs::path p; ~RemoveTree() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{fake};
    fs::create_directories(fake / "net");
    fs::create_directories(fake / "1234" / "fd");
    fs::create_directories(fake / "77");
    fs::create_directories(fake / "self-not-a-pid");
    std::ofstream(fake / "net" / "tcp") <<
        "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
        "   0: 0100007F:44D5 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 4243 1 0000000000000000 100 0 0 10 0\n"
        "   1: 0100007F:D431 0100007F:44D5 01 00000000:00000000 00:00000000 00000000  1000        0 4242 1 0000000000000000 20 4 30 10 -1\n"
        "   2: 0100007F:D432 0100007F:44D5 06 00000000:00000000 03:00000000 00000000     0        0 0 3 0000000000000000\n";
    fs::create_symlink("socket:[4242]", fake / "1234" / "fd" / "3");
    fs::create_symlink("socket:[4243]", fake / "1234" / "fd" / "4");
    CHECK(wsm::core::loopback_tcp_owner(0xD431, 0x44D5, fake) == 1234);
    CHECK(!wsm::core::loopback_tcp_owner(0x44D5, 0xD431, fake));                 // the other end has no owner here
    CHECK(!wsm::core::loopback_tcp_owner(0xD432, 0x44D5, fake));                 // TIME_WAIT, not ESTABLISHED
    CHECK(wsm::core::tcp_listener_owner(0x44D5, fake) == 1234);
    CHECK(!wsm::core::tcp_listener_owner(0xD431, fake));                         // not a LISTEN row
    CHECK(!wsm::core::tcp_listener_owner(0x44D5, fake / "missing"));

    // processes_running_executable: /proc/<pid>/exe is the same file (dev and inode).
    const fs::path exe = fake / "qemu-system-x86_64";
    std::ofstream(exe) << "x";
    std::ofstream(fake / "other") << "y";
    fs::create_symlink(exe, fake / "77" / "exe");
    fs::create_symlink(fake / "other", fake / "1234" / "exe");
    const auto pids = wsm::runtime::processes_running_executable(exe, fake);
    CHECK(pids.size() == 1 && pids[0] == 77);
    CHECK(wsm::runtime::processes_running_executable(fake / "nope", fake).empty());
    CHECK(wsm::runtime::runtime_qemu_executable("/r") == "/r/runtime/reims-ctl/qemu/current/bin/qemu-system-x86_64");

    // A socket held by several pids: the host only when every owner is readable and none is QEMU.
    HttpRequest shared;
    shared.peer_port = 0xD431;
    shared.local_port = 0x44D5;
    CHECK(!wsm::http::peer_is_guest_at(shared, fake));                              // 1234 alone, not QEMU
    fs::create_directories(fake / "1235" / "fd");
    fs::create_symlink("socket:[4242]", fake / "1235" / "fd" / "5");
    CHECK(wsm::http::peer_is_guest_at(shared, fake));                               // 1235 has no readable exe
    CHECK(wsm::core::loopback_tcp_owners(0xD431, 0x44D5, fake).size() == 2);
    // P2-PROC: exact link match only, and every holder found: near-miss links, a long link and a
    // non-pid dir own nothing; a third holder whose match follows other fds is still reported.
    fs::create_directories(fake / "1236" / "fd");
    fs::create_symlink("socket:[42420]", fake / "1236" / "fd" / "3");
    fs::create_symlink("socket:[4242", fake / "1236" / "fd" / "4");
    fs::create_symlink("xsocket:[4242]", fake / "1236" / "fd" / "5");
    fs::create_symlink("socket:[4242]" + std::string(80, 'x'), fake / "1236" / "fd" / "6");
    fs::create_directories(fake / "12a" / "fd");
    fs::create_symlink("socket:[4242]", fake / "12a" / "fd" / "3");
    CHECK(wsm::core::loopback_tcp_owners(0xD431, 0x44D5, fake).size() == 2);
    fs::create_directories(fake / "1237" / "fd");
    fs::create_symlink("/dev/null", fake / "1237" / "fd" / "0");
    fs::create_symlink("pipe:[9]", fake / "1237" / "fd" / "1");
    fs::create_symlink("socket:[4242]", fake / "1237" / "fd" / "9");
    {
        auto all = wsm::core::loopback_tcp_owners(0xD431, 0x44D5, fake);
        std::sort(all.begin(), all.end());
        CHECK((all == std::vector<pid_t>{1234, 1235, 1237}));
    }
    // FW M-1: an fd dir that fails with another error than EACCES/ENOENT/ESRCH (here ENOTDIR) fails
    // the whole scan closed: an owner hidden there could be QEMU.
    fs::create_directories(fake / "1238");
    std::ofstream(fake / "1238" / "fd") << "not a dir";
    CHECK(wsm::core::loopback_tcp_owners(0xD431, 0x44D5, fake).empty());
    fs::remove_all(fake / "1238");
    fs::remove_all(fake / "1236");
    fs::remove_all(fake / "1237");
    fs::remove_all(fake / "12a");
    fs::create_symlink(exe, fake / "1235" / "exe");
    CHECK(wsm::http::peer_is_guest_at(shared, fake));                               // QEMU scanned after the other owner
    fs::remove(fake / "1234" / "exe");
    fs::remove(fake / "1235" / "exe");
    fs::create_symlink(exe, fake / "1234" / "exe");
    fs::create_symlink(fake / "other", fake / "1235" / "exe");
    CHECK(wsm::http::peer_is_guest_at(shared, fake));                               // QEMU scanned first
    std::cout << "wsmac_api_router_tests passed\n";
    return 0;
}
