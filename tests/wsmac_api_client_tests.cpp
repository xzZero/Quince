// wsm::api client (P2 A1): bearer header, JSON POST, status pass-through, Content-Type, the
// 16 MiB reply cap, bounded waits on a closed or silent port, and ensure_service. Ephemeral ports only.
#include "wsm/api_client.hpp"
#include "wsm/api_router.hpp"
#include "wsm/http_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using std::chrono::steady_clock;
using namespace std::chrono_literals;
using wsm::http::HttpRequest;
using wsm::http::json_response;

// A socket listening on 127.0.0.1:0 that never accepts: connects succeed, nothing answers.
static int silent_listener(uint16_t& port) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    listen(s, 4);
    socklen_t len = sizeof(addr);
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    port = ntohs(addr.sin_port);
    return s;
}

static int run() {
    // This test process serves the API, so api::request may send it the token (per-connection check).
    wsm::core::trusted_api_server() = std::filesystem::read_symlink("/proc/self/exe");
    uint16_t port = 0;
    {   // The router checks Host against the port, so pick the port first.
        wsm::http::ApiRouter probe("tok", 0);
        wsm::http::HttpServer s(probe);
        std::string err;
        CHECK(s.listen(0, err));
        port = s.port();
        s.stop();
    }
    wsm::http::ApiRouter router("tok", port);
    router.add({"GET", "/api/ping", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"ok", true}}); }});
    router.add({"GET", "/api/health", [](const HttpRequest&, const nlohmann::json&) { return json_response(200, {{"status", "ok"}}); }});
    router.add({"POST", "/api/echo", [&](const HttpRequest& r, const nlohmann::json& body) {
        auto it = r.headers.find("content-length");
        return json_response(200, {{"body", body}, {"length", it == r.headers.end() ? "" : it->second}});
    }});
    router.add({"GET", "/api/big", [](const HttpRequest&, const nlohmann::json&) {
        return wsm::http::HttpResponse{200, std::string((16u << 20) + 1, 'x'), "text/plain", {}};
    }});
    router.add({"GET", "/api/mib", [](const HttpRequest&, const nlohmann::json&) {
        return wsm::http::HttpResponse{200, std::string(1u << 20, 'y'), "text/plain", {}};
    }});
    std::string status_instance = "sonoma-t";
    router.add({"GET", "/api/vm/status", [&](const HttpRequest&, const nlohmann::json&) {
        if (status_instance.empty()) return json_response(200, {{"state", "stopped"}});
        return json_response(200, {{"state", "stopped"}, {"instance", status_instance}});
    }});
    wsm::http::HttpServer server(router);
    std::string err;
    CHECK(server.listen(port, err));
    server.start();

    auto ok = wsm::api::request("GET", "/api/ping", "tok", {}, 2000, port);
    CHECK(ok.status == 200 && nlohmann::json::parse(ok.body)["ok"] == true);
    CHECK(ok.content_type == "application/json");
    CHECK(wsm::api::request("GET", "/api/ping", "", {}, 2000, port).status == 401);      // no header without a token
    CHECK(wsm::api::request("GET", "/api/ping", "bad", {}, 2000, port).status == 401);
    auto e = wsm::api::request("POST", "/api/echo", "tok", R"({"a":1})", 2000, port);
    CHECK(e.status == 200);
    auto ej = nlohmann::json::parse(e.body);
    CHECK(ej["body"]["a"] == 1 && ej["length"] == "7");
    auto mib = wsm::api::request("GET", "/api/mib", "tok", {}, 5000, port);
    CHECK(mib.status == 200 && mib.body.size() == (1u << 20) && mib.content_type == "text/plain");   // many recv() calls
    CHECK(wsm::api::request("GET", "/api/big", "tok", {}, 10000, port).status == 0);   // over the 16 MiB cap

    // L-302: the Manager and the CLI take the instance from quinced, not from local files.
    CHECK(wsm::api::service_instance("tok", port) == std::optional<std::string>("sonoma-t"));
    CHECK(!wsm::api::service_instance("bad", port));            // 401
    status_instance.clear();
    CHECK(!wsm::api::service_instance("tok", port));            // no "instance" field

    // M3: the token goes only to this install's quinced. This test process is the listener here.
    // start never runs the real systemctl here: every call passes a recording double.
    CHECK(wsm::core::tcp_listener_owner(port) == getpid());
    int starts = 0;
    auto start_false = [&starts] { ++starts; return false; };
    auto yes = [](const std::filesystem::path&, uint16_t) { return true; };
    auto no = [](const std::filesystem::path&, uint16_t) { return false; };
    const std::string other = wsm::api::ensure_service("/nonexistent", port, 3, start_false);   // listening, but not quinced
    CHECK(!other.empty() && other.find("quinced") != std::string::npos && other.find(std::to_string(port)) != std::string::npos);
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_false, yes).empty());
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_false, no) ==
          "Another program, not this Quince's quinced, is listening on 127.0.0.1:" + std::to_string(port) +
          ". The API token is not sent to it.");
    CHECK(starts == 0);
    // AppImage mode: the unit's quinced runs from another mount, so the listener is accepted by MainPID (a pid
    // only, no byte comparison), and still only as this user. This process is the listener.
    setenv("APPIMAGE", "/nonexistent/Quince.AppImage", 1);
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_false, no, [] { return getpid(); }).empty());   // pid == MainPID
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_false, no, [] { return getpid() + 1; }) ==
          "Another program, not this Quince's quinced, is listening on 127.0.0.1:" + std::to_string(port) +
          ". The API token is not sent to it.");                                                                 // pid != MainPID
    CHECK(!wsm::api::ensure_service("/nonexistent", port, 3, start_false, no, [] { return pid_t(0); }).empty()); // unreadable: closed
    CHECK(!wsm::api::ensure_service("/nonexistent", port, 3, start_false, no, {}).empty());
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_false, yes, [] { return pid_t(0); }).empty()); // same file still passes
    unsetenv("APPIMAGE");
    CHECK(!wsm::api::ensure_service("/nonexistent", port, 3, start_false, no, [] { return getpid(); }).empty()); // not an AppImage: unchanged
    // daemon_running (quit): AppImage mode follows the unit's MainPID, not the file.
    {
        auto file_yes = [] { return true; };
        auto file_no = [] { return false; };
        unsetenv("APPIMAGE");
        CHECK(wsm::api::daemon_running([] { return pid_t(0); }, file_yes));
        CHECK(!wsm::api::daemon_running([] { return getpid(); }, file_no));    // not an AppImage: MainPID is ignored
        setenv("APPIMAGE", "/nonexistent/Quince.AppImage", 1);
        CHECK(wsm::api::daemon_running([] { return getpid(); }, file_no));     // the unit's quinced is alive
        CHECK(!wsm::api::daemon_running([] { return pid_t(0); }, file_yes));   // no MainPID: not running
        CHECK(!wsm::api::daemon_running([] { return pid_t(2147483646); }, file_yes));   // dead pid
        CHECK(!wsm::api::daemon_running({}, file_yes));
        unsetenv("APPIMAGE");
    }
    // A hung systemctl must not block the CLI: the read has a deadline, and the child is ended.
    {
        const std::string dir = std::filesystem::temp_directory_path().string() + "/mainpid-" + std::to_string(getpid());
        std::filesystem::create_directories(dir);
        const auto stub = [&](const char* name, const char* body) {
            const std::string p = dir + "/" + name;
            std::ofstream(p) << "#!/bin/sh\n" << body << "\n";
            std::filesystem::permissions(p, std::filesystem::perms::owner_all);
            return p;
        };
        CHECK(wsm::api::unit_main_pid_from(stub("ok", "echo 4242"), 5s) == 4242);
        CHECK(wsm::api::unit_main_pid_from(stub("zero", "echo 0"), 5s) == 0);
        CHECK(wsm::api::unit_main_pid_from(stub("junk", "echo nope"), 5s) == 0);
        CHECK(wsm::api::unit_main_pid_from(dir + "/missing", 5s) == 0);
        const auto t0 = steady_clock::now();
        CHECK(wsm::api::unit_main_pid_from(stub("hang", "exec sleep 30"), 300ms) == 0);
        CHECK(steady_clock::now() - t0 < 5s);
        std::filesystem::remove_all(dir);
    }
    server.stop();
    CHECK(!wsm::core::tcp_listener_owner(port));

    // Closed port: status 0, and ensure_service fails when the daemon does not come up.
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, 1000, port).status == 0);
    unsetenv("QUINCE_ROOT");
    auto t2 = steady_clock::now();
    std::string failed = wsm::api::ensure_service("", port, 3, start_false, yes);   // relative dir: refused at once (F-07)
    CHECK(failed.find("quinced") != std::string::npos && failed.find(std::to_string(port)) != std::string::npos);
    CHECK(steady_clock::now() - t2 < 2500ms && starts == 0);
    const auto empty_dir = std::filesystem::temp_directory_path() / ("quince-api-client-" + std::to_string(getpid()));
    std::filesystem::create_directories(empty_dir);
    t2 = steady_clock::now();
    failed = wsm::api::ensure_service(empty_dir, port, 3, start_false, yes);   // no unit, no <dir>/quinced
    CHECK(failed.find("quinced.service") != std::string::npos && failed.find(std::to_string(port)) != std::string::npos);
    CHECK(steady_clock::now() - t2 < 2500ms && starts == 1);
    // S1 (A1 minor): no executable <dir>/quinced: fails at once, naming the path (no 100 ms polls).
    CHECK(failed.find((empty_dir / "quinced").string() + " is not an executable file") != std::string::npos);
    CHECK(steady_clock::now() - t2 < 100ms);
    setenv("QUINCE_ROOT", empty_dir.c_str(), 1);   // a dev root: the unit would not see it
    CHECK(!wsm::api::ensure_service(empty_dir, port, 3, start_false, yes).empty() && starts == 1);
    std::ofstream(empty_dir / "quinced") << "#!/bin/sh\n";   // a plain file, not executable
    t2 = steady_clock::now();
    failed = wsm::api::ensure_service(empty_dir, port, 3, start_false, yes);
    CHECK(failed.find((empty_dir / "quinced").string() + " is not an executable file") != std::string::npos);
    CHECK(steady_clock::now() - t2 < 100ms && starts == 1);
    unsetenv("QUINCE_ROOT");
    std::error_code ec;
    std::filesystem::remove_all(empty_dir, ec);

    // ensure_service_uses_unit_in_appimage: with APPIMAGE set only the unit starts; <dir>/quinced is never spawned.
    {
        const auto dir = std::filesystem::temp_directory_path() / ("quince-appimage-svc-" + std::to_string(getpid()));
        std::filesystem::create_directories(dir);
        const auto marker = dir / "spawned";
        std::ofstream(dir / "quinced") << "#!/bin/sh\ntouch '" << marker.string() << "'\n";
        chmod((dir / "quinced").c_str(), 0755);
        setenv("APPIMAGE", (dir / "Quince.AppImage").c_str(), 1);
        const int before = starts;
        auto r = wsm::api::ensure_service(dir, port, 3, start_false, yes);
        CHECK(r.find("quinced.service") != std::string::npos && r.find("not an executable") == std::string::npos);
        CHECK(starts == before + 1);
        std::this_thread::sleep_for(300ms);
        CHECK(!std::filesystem::exists(marker));
        setenv("QUINCE_ROOT", dir.c_str(), 1);   // even a dev root does not make it spawn
        r = wsm::api::ensure_service(dir, port, 3, start_false, yes);
        CHECK(starts == before + 2);
        unsetenv("QUINCE_ROOT");
        unsetenv("APPIMAGE");
        std::this_thread::sleep_for(300ms);
        CHECK(!std::filesystem::exists(marker));
        std::filesystem::remove_all(dir);
    }

    // The unit starts the service: ensure_service waits for it, then verifies it.
    std::optional<wsm::http::HttpServer> restarted;
    auto start_server = [&] {
        restarted.emplace(router);
        std::string e2;
        if (!restarted->listen(port, e2)) return false;
        restarted->start();
        return true;
    };
    auto self = [](const std::filesystem::path&, uint16_t p) { return wsm::core::verify_api_listener(wsm::core::trusted_api_server(), p); };
    CHECK(wsm::api::ensure_service("/nonexistent", port, 3, start_server, self).empty());
    CHECK(restarted && restarted->port() == port);
    restarted->stop();

    // A server that sends no Content-Type: content_type is empty.
    {
        uint16_t bare_port = 0;
        const int bare = silent_listener(bare_port);
        std::thread answer([bare] {
            const int c = accept4(bare, nullptr, nullptr, SOCK_CLOEXEC);
            char buf[4096];
            if (recv(c, buf, sizeof(buf), 0) > 0) {
                const std::string r = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
                send(c, r.data(), r.size(), MSG_NOSIGNAL);
            }
            close(c);
        });
        const auto bare_reply = wsm::api::request("GET", "/x", "", {}, 5000, bare_port);
        answer.join();
        close(bare);
        CHECK(bare_reply.status == 200 && bare_reply.body == "ok" && bare_reply.content_type.empty());
    }

    // A server that accepts and closes at once (like a 503 at the connection cap): the token
    // check gives up soon, not at the 10 s timeout (A4 hardening).
    {
        uint16_t shut_port = 0;
        const int shut = silent_listener(shut_port);
        std::thread closer([shut] { close(accept4(shut, nullptr, nullptr, SOCK_CLOEXEC)); });
        const auto t1 = steady_clock::now();
        CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, 10000, shut_port).status == 0);
        CHECK(steady_clock::now() - t1 < 2s);
        closer.join();
        close(shut);
    }

    // A server that never answers: status 0 within timeout + 1 s.
    uint16_t silent_port = 0;
    const int silent = silent_listener(silent_port);
    CHECK(silent_port != 0);
    const auto t0 = steady_clock::now();
    CHECK(wsm::api::request("GET", "/api/ping", "tok", {}, 500, silent_port).status == 0);
    CHECK(steady_clock::now() - t0 < 1500ms);
    close(silent);
    return 0;
}

int main() {
    const int rc = run();
    if (rc == 0) std::cout << "wsmac_api_client_tests passed\n";
    return rc;
}
