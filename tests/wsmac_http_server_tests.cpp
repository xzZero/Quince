// Bounded HTTP server and api_client (TD-04): one total read deadline per connection
// (slow-loris), request size cap, connection cap, a clean stop and a restart on the same port.
#include "wsm/api_client.hpp"
#include "wsm/api_listener.hpp"
#include "wsm/api_router.hpp"
#include "wsm/http_server.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/tcp_owner.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using std::chrono::steady_clock;
using namespace std::chrono_literals;

static int raw_connect(uint16_t port) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { close(s); return -1; }
    return s;
}

static void send_str(int s, const std::string& data) {
    send(s, data.data(), data.size(), MSG_NOSIGNAL);
}

// Everything received until the peer closes, or until timeout_ms passes.
static std::string recv_until_close(int s, int timeout_ms) {
    std::string out;
    const auto deadline = steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady_clock::now()).count();
        if (left <= 0) break;
        pollfd p{s, POLLIN, 0};
        if (poll(&p, 1, static_cast<int>(left)) <= 0) break;
        char buf[4096];
        const ssize_t n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    close(s);
    return out;
}

static std::string raw_roundtrip(uint16_t port, const std::string& data) {
    int s = raw_connect(port);
    if (s < 0) return {};
    send_str(s, data);
    return recv_until_close(s, 10000);
}

static std::string ping_request(uint16_t port) {
    return "GET /api/ping HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\nAuthorization: Bearer tok\r\n\r\n";
}

static int run() {
    using wsm::http::HttpRequest;
    using wsm::http::json_response;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe");
    // This test process serves the API, so api::request may send it the token.
    wsm::core::trusted_api_server() = self;
    // The router checks Host against the port, which is only known after listen(); the
    // router keeps a reference, so it is built after the port is chosen by a probe server.
    uint16_t port = 0;
    {
        wsm::http::ApiRouter probe("tok", 0);
        wsm::http::HttpServer s(probe);
        std::string err;
        CHECK(s.listen(0, err));
        port = s.port();
        CHECK(port != 0);
        s.stop();
    }
    wsm::http::ApiRouter router("tok", port);
    router.add({"GET", "/api/ping", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); }});
    router.add({"POST", "/api/echo", [](const HttpRequest&, const nlohmann::json& body) { return json_response(200, body); }});
    // H5: the server records the connection's ports; the owner of the client end is this process.
    router.add({"GET", "/api/peer", [](const HttpRequest& r, const nlohmann::json&) {
        const auto owner = wsm::core::loopback_tcp_owner(r.peer_port, r.local_port);
        return json_response(200, {{"peer", r.peer_port}, {"local", r.local_port},
                                   {"owner", owner ? static_cast<int64_t>(*owner) : -1}, {"guest", wsm::http::peer_is_guest(r)}});
    }});
    router.add({"GET", "/api/huge", [](const HttpRequest&, const nlohmann::json&) {
        return wsm::http::HttpResponse{200, std::string(64u << 20, 'z'), "text/plain", {}};
    }});
    // A job route and the job status route, shaped like quinced's, for wsm::api::run_job.
    wsm::runtime::JobRunner jobs;
    router.add({"POST", "/api/job", [&jobs](const HttpRequest&, const nlohmann::json& body) {
        const auto ms = body.at("ms").get<int>();
        const bool fail = body.value("fail", false);
        const auto id = jobs.start("job" + std::to_string(ms), [ms, fail]() -> nlohmann::json {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            if (fail) throw std::runtime_error("job broke");
            return {{"ok", true}, {"slept", ms}};
        });
        return json_response(202, {{"ok", true}, {"job", id}});
    }});
    router.add({"GET", "/api/jobs", [&jobs](const HttpRequest& r, const nlohmann::json&) {
        const auto st = jobs.status(std::stoull(*wsm::http::query_param(r.query, "id")));
        return st ? json_response(200, *st) : json_response(404, {{"ok", false}});
    }, std::chrono::milliseconds(10000), false});
    // 1 s deadline for the slow-loris check; the connection cap is tested on its own server below.
    wsm::http::HttpServer s(router, {32, 1000ms, 1024});
    std::string err;
    CHECK(s.listen(port, err));
    CHECK(s.port() == port);
    s.start();
    const std::string p = std::to_string(port);
    // Client timeouts for checks on the reply, not on its timing: a loaded host may stall this
    // test for seconds.
    constexpr uint32_t kWait = 10000;

    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 200);
    CHECK(wsm::api::request("GET", "/api/ping", "", {}, kWait, port).status == 401);
    auto e = wsm::api::request("POST", "/api/echo", "tok", R"({"a":1})", kWait, port);
    CHECK(e.status == 200 && nlohmann::json::parse(e.body)["a"] == 1);
    CHECK(wsm::api::request("POST", "/api/echo", "tok", {}, kWait, port).body == "{}");
    const auto peer = nlohmann::json::parse(wsm::api::request("GET", "/api/peer", "tok", {}, kWait, port).body);
    CHECK(peer["local"] == port && peer["peer"] != 0 && peer["peer"] != port);
    CHECK(peer["owner"] == static_cast<int64_t>(getpid()) && peer["guest"] == false);
    int slow = raw_connect(port);
    send_str(slow, "GET /api/ping HTTP/1.1\r\nHost: 127.0.0.1:");   // slow-loris
    auto t0 = steady_clock::now();
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 200);              // not blocked by it
    CHECK(recv_until_close(slow, 3000).empty() && steady_clock::now() - t0 < 2s);                     // closed at the deadline
    CHECK(raw_roundtrip(port, "POST /api/echo HTTP/1.1\r\nHost: 127.0.0.1:" + p + "\r\nContent-Length: 5000\r\n\r\n" + std::string(5000, 'x')).rfind("HTTP/1.1 413", 0) == 0);
    CHECK(raw_roundtrip(port, std::string(2000, 'x')).rfind("HTTP/1.1 413", 0) == 0);                 // no header end within the cap
    CHECK(raw_roundtrip(port, "garbage\r\n\r\n").rfind("HTTP/1.1 400", 0) == 0);
    CHECK(raw_roundtrip(port, ping_request(port)).rfind("HTTP/1.1 200", 0) == 0);
    // Connection cap, on a server of its own: when it starts it holds no connection (above, a
    // handler may still hold its slot after its client saw the close), and its long deadline
    // keeps the idle connections counted however long a loaded host stalls this test.
    {
        uint16_t cap_port = 0;
        {
            wsm::http::HttpServer probe(router);
            CHECK(probe.listen(0, err));
            cap_port = probe.port();
        }
        wsm::http::ApiRouter cap_router("tok", cap_port);
        cap_router.add({"GET", "/api/ping", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); }});
        wsm::http::HttpServer capped(cap_router, {4, 60000ms, 1024});
        CHECK(capped.listen(cap_port, err));
        capped.start();
        std::vector<int> idle;
        for (int i = 0; i < 4; ++i) idle.push_back(raw_connect(cap_port));
        // accept() takes queued connections in order, so the 4 idle ones fill the cap first. The
        // 5th sends nothing: the server answers before reading, so nothing is unread at its close.
        CHECK(recv_until_close(raw_connect(cap_port), 10000).rfind("HTTP/1.1 503", 0) == 0);        // connection cap
        for (auto s2 : idle) close(s2);
        // The handlers free their slots once they see the closes: wait for that. A request may
        // still get the 503 as a reset (status 0): the server closes unread, so the request sent
        // after its close is answered with a reset, which drops the 503 before it is read.
        auto freed = wsm::api::request("GET", "/api/ping", "", {}, kWait, cap_port);
        for (const auto until = steady_clock::now() + 10s; (freed.status == 503 || freed.status == 0) && steady_clock::now() < until;)
            freed = wsm::api::request("GET", "/api/ping", "", {}, kWait, cap_port);
        CHECK(freed.status == 401);
        CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, cap_port).status == 200);   // slots freed
        capped.stop();
    }
    auto done = wsm::api::run_job("/api/job", {{"ms", 700}}, "tok", kWait, port);                  // polled to the end
    CHECK(done && (*done)["ok"] == true && (*done)["slept"] == 700);
    auto failed = wsm::api::run_job("/api/job", {{"ms", 10}, {"fail", true}}, "tok", kWait, port);
    CHECK(failed && (*failed)["ok"] == false && (*failed)["error"] == "job broke");
    CHECK(!wsm::api::run_job("/api/job", {{"ms", 3000}}, "tok", 800, port));                         // timeout
    auto direct = wsm::api::run_job("/api/echo", {{"ok", false}, {"error", "now"}}, "tok", kWait, port);  // not a job
    CHECK(direct && (*direct)["error"] == "now");
    // Review item 9: a client sends the token only to this install's daemon, run by this user.
    const std::filesystem::path other_exe = "/bin/sh";
    CHECK(wsm::core::verify_api_listener(self, port));                    // the listener is this exe
    CHECK(!wsm::core::verify_api_listener(other_exe, port));              // another program
    CHECK(wsm::core::sibling_daemon_exe() == self.parent_path() / "quinced");
    CHECK(wsm::core::process_is_api_server(getpid(), self));
    CHECK(!wsm::core::process_is_api_server(1, self));                    // another file (and another user)
    CHECK(!wsm::core::process_is_api_server(getpid(), ""));               // empty exe_dir() gives ""
    CHECK(!wsm::core::process_is_api_server(getpid(), self.filename()));  // relative: never trusted
    // P2 review M4: the check runs on every connection that carries the token.
    wsm::core::trusted_api_server() = other_exe;
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 0);           // not sent
    CHECK(wsm::api::request("GET", "/api/ping", "", {}, kWait, port).status == 401);            // no token: no check
    CHECK(!wsm::api::run_job("/api/job", {{"ms", 10}}, "tok", 1000, port));
    wsm::core::trusted_api_server() = self;
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 200);
    // P2 review L8: only a listener on 127.0.0.1 counts. Another loopback address stands in
    // for 0.0.0.0 or a LAN address.
    {
        int any = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.2", &a.sin_addr);
        socklen_t alen = sizeof(a);
        CHECK(bind(any, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && ::listen(any, 1) == 0 &&
              getsockname(any, reinterpret_cast<sockaddr*>(&a), &alen) == 0);
        CHECK(!wsm::core::tcp_listener_owner(ntohs(a.sin_port)));
        close(any);
        CHECK(wsm::core::tcp_listener_owner(port) == getpid());
        CHECK(wsm::core::tcp_listener_owners(port) == std::vector<pid_t>{getpid()});
    }
    std::this_thread::sleep_for(2500ms);   // let the 3 s job end before the runner goes away
    s.stop();
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, 500, port).status == 0);
    CHECK(!wsm::core::verify_api_listener(self, port));                                         // nobody listens

    // Restart: the port is free again at once after stop() (SO_REUSEADDR over TIME_WAIT), but a
    // second live server on it still fails.
    {
        wsm::http::HttpServer first(router);
        CHECK(first.listen(port, err));
        first.start();
        CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 200);
        const auto t1 = steady_clock::now();
        first.stop();
        CHECK(steady_clock::now() - t1 < 1s);
        wsm::http::HttpServer again(router);
        CHECK(again.listen(port, err));
        again.start();
        CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, kWait, port).status == 200);
        wsm::http::HttpServer twin(router);
        CHECK(!twin.listen(port, err) && err.find(std::to_string(port)) != std::string::npos);
        again.stop();
    }
    // A client that never reads a large reply holds its slot only for the send timeout (about
    // 5 s), so stop() finishes well before its 10 s wait (A4 hardening).
    {
        wsm::http::HttpServer hog(router);
        CHECK(hog.listen(port, err));
        hog.start();
        int reader = raw_connect(port);
        send_str(reader, "GET /api/huge HTTP/1.1\r\nHost: 127.0.0.1:" + p + "\r\nAuthorization: Bearer tok\r\n\r\n");
        std::this_thread::sleep_for(500ms);   // the handler is now blocked in send()
        const auto t2 = steady_clock::now();
        hog.stop();
        CHECK(steady_clock::now() - t2 < 8s);
        close(reader);
    }
    return 0;
}

int main() {
    const int rc = run();
    if (rc == 0) std::cout << "wsmac_http_server_tests passed\n";
    return rc;
}
