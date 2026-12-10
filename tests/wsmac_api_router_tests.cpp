// ApiRouter security gates (TD-01, TD-40): Host/Origin checks, bearer auth, JSON-only POST,
// exclusive lock, per-route timeout and the exception boundary.
#include "wsm/api_router.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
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
    wsm::http::ApiRouter r("tok", 17521);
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
        Sleep(2000);
        return json_response(200, {{"ok", true}});
    }, 100ms, false});
    r.add({"GET", "/api/hold", [](const HttpRequest&, const nlohmann::json&) {
        Sleep(1000);
        return json_response(200, {{"ok", true}});
    }, 3000ms});
    r.add({"GET", "/api/quick", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); },
           100ms});
    r.add({"GET", "/ui/*", [](const HttpRequest& q, const nlohmann::json&) { return HttpResponse{200, q.path, "text/plain"}; },
           10000ms, false, true});

    const Headers H = {{"host", "127.0.0.1:17521"}, {"authorization", "Bearer tok"}};
    const Headers json_ct = {{"content-type", "application/json; charset=utf-8"}};

    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "10.0.2.2:17521"}, {"authorization", "Bearer tok"}})).status == 403); // host_from_guest_rejected
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "evil.example:17521"}, {"authorization", "Bearer tok"}})).status == 403); // DNS rebinding
    CHECK(r.dispatch(req("GET", "/api/echo", {{"authorization", "Bearer tok"}})).status == 403);                              // no Host
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17521"}, {"origin", "http://evil.example"}, {"authorization", "Bearer tok"}})).status == 403);
    CHECK(r.dispatch(req("GET", "/api/echo", with(H, {{"origin", "http://127.0.0.1:17521"}}))).status == 200);
    CHECK(r.dispatch(req("GET", "/api/echo", with(H, {{"host", "LOCALHOST:17521"}}))).status == 200);
    auto noauth = r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17521"}}));
    CHECK(noauth.status == 401);
    bool has_www_auth = false;
    for (const auto& [k, v] : noauth.headers) has_www_auth |= k == "WWW-Authenticate" && v == "Bearer";
    CHECK(has_www_auth);
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17521"}, {"authorization", "Bearer tok2"}})).status == 401);
    CHECK(r.dispatch(req("GET", "/api/echo", {{"host", "127.0.0.1:17521"}, {"authorization", "Bearer to"}})).status == 401);
    CHECK(r.dispatch(req("GET", "/", {{"host", "localhost:17521"}})).status == 200);       // public
    CHECK(r.dispatch(req("GET", "/ui/app.js", {{"host", "localhost:17521"}})).body == "/ui/app.js"); // public prefix
    CHECK(r.dispatch(req("OPTIONS", "/api/echo", H)).status == 405);
    CHECK(r.dispatch(req("GET", "/api/nope", H)).status == 404);
    CHECK(r.dispatch(req("DELETE", "/api/echo", H)).status == 405);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, {{"content-type", "text/plain"}}), "{}")).status == 415);   // CSRF form/text POST
    CHECK(r.dispatch(req("POST", "/api/echo", H, "{}")).status == 415);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "not json")).status == 400);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "[1]")).status == 400);
    CHECK(r.dispatch(req("POST", "/api/echo", with(H, json_ct), "")).status == 400);
    auto u = r.dispatch(req("POST", "/api/echo", with(H, json_ct), R"({"path":"C:\\Users\\Zo\u00eb\\a b.dmg"})"));   // utf8_body_roundtrip
    CHECK(u.status == 200 && nlohmann::json::parse(u.body).at("path") == "C:\\Users\\Zo\xC3\xAB\\a b.dmg");
    CHECK(r.dispatch(req("POST", "/api/throw-json", with(H, json_ct), "{}")).status == 400);
    auto t = r.dispatch(req("POST", "/api/throw", with(H, json_ct), "{}"));
    CHECK(t.status == 500 && t.body.find("secret detail") == std::string::npos);
    auto t0 = steady_clock::now();
    CHECK(r.dispatch(req("GET", "/api/slow", H)).status == 504);
    CHECK(steady_clock::now() - t0 < 1s);
    std::thread holder([&] { r.dispatch(req("GET", "/api/hold", H)); });
    Sleep(200);
    CHECK(r.dispatch(req("GET", "/api/quick", H)).status == 503);                          // exclusive busy
    holder.join();
    CHECK(r.dispatch(req("GET", "/api/quick", H)).status == 200);                          // lock released
    for (auto* resp : {&noauth, &t, &u}) CHECK(wsm::http::serialize_response(*resp).find("Access-Control") == std::string::npos);
    Sleep(2500);   // let the detached slow handler finish before the router goes out of scope

    // Stuck-thread cap: 8 abandoned handlers, then 503 without starting a ninth.
    wsm::http::ApiRouter stuck("tok", 17521);
    stuck.add({"GET", "/api/stuck", [](const HttpRequest&, const nlohmann::json&) {
        Sleep(1500);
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
    Sleep(2500);
    CHECK(stuck.dispatch(req("GET", "/api/stuck", H)).status == 504);                       // slots freed
    Sleep(2000);

    // L-102: a timed-out exclusive handler keeps the exclusive slot until it returns. Other
    // exclusive requests get a fast 503 and never run beside it; shared routes still run.
    wsm::http::ApiRouter excl("tok", 17521);
    std::atomic<int> ran{0};
    excl.add({"GET", "/api/reims-create", [](const HttpRequest&, const nlohmann::json&) {
        Sleep(1500);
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
    Sleep(1600);                                                                              // stuck handler returns
    CHECK(excl.dispatch(req("GET", "/api/reims-delete", H)).status == 200 && ran == 1);

    // H5: the guest is known by its connection's owner (QEMU's slirp), not by the Host header
    // it controls. Guest connections reach only routes marked guest_reachable.
    wsm::http::ApiRouter g("tok", 17521);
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
    const Headers guest_host = {{"host", "10.0.2.2:17521"}, {"authorization", "Bearer tok"}};
    CHECK(g.dispatch(req("GET", "/api/echo", H)).status == 403);                 // loopback Host, valid token
    CHECK(g.dispatch(req("GET", "/", {{"host", "127.0.0.1:17521"}})).status == 403);   // public route too
    CHECK(g.dispatch(req("GET", "/api/nope", H)).status == 403);
    CHECK(g.dispatch(req("GET", "/api/interop", guest_host)).status == 200);
    CHECK(g.dispatch(req("GET", "/api/interop", {{"host", "10.0.2.2:17521"}})).status == 401);   // still needs a token
    guest = false;
    CHECK(g.dispatch(req("GET", "/api/echo", H)).status == 200);
    CHECK(g.dispatch(req("GET", "/api/interop", guest_host)).status == 403);     // host_from_guest_rejected
    CHECK(wsm::http::is_qemu_image(L"H:\\WSMac\\runtime\\reims-ctl\\qemu\\current\\bin\\QEMU-system-x86_64.exe"));
    CHECK(wsm::http::is_qemu_image(L"C:\\Program Files\\qemu\\qemu-system-aarch64w.exe"));
    CHECK(!wsm::http::is_qemu_image(L"C:\\x\\wsmacd.exe") && !wsm::http::is_qemu_image(L"C:\\qemu-system\\ssh.exe"));
    CHECK(!wsm::http::is_qemu_image(L""));
    HttpRequest in_process;                                                       // no socket: peer_port 0
    CHECK(!wsm::http::peer_is_guest(in_process));
    in_process.peer_port = 1; in_process.local_port = 1;                          // no such connection
    CHECK(wsm::http::peer_is_guest(in_process));                                  // unknown owner: fail closed
    std::cout << "wsmac_api_router_tests passed\n";
    return 0;
}
