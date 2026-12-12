#pragma once
// Minimal client for the quinced loopback API (header-only, POSIX sockets).
#include "wsm/api_listener.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/tcp_owner.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace wsm::api {

// A longer reply (headers included) is dropped: status 0.
inline constexpr size_t kMaxReplyBytes = 16u << 20;

struct Reply {
    int status = 0;  // 0: no connection or no reply
    std::string body;
    std::string content_type;  // the Content-Type header value, empty when absent
};

// quinced.service's MainPID (systemctl --user show -p MainPID --value), 0 when unreadable, not
// running or when `systemctl` sends no answer within `timeout` (the read deadline; then it is ended; a
// child that closes stdout but lingers is waited for at most 5 s more). Absolute path, no shell.
inline pid_t unit_main_pid_from(const std::string& systemctl, std::chrono::milliseconds timeout) {
    int out = -1;
    wsm::runtime::SpawnOptions o;
    o.stdout_read = &out;
    const pid_t pid = wsm::runtime::spawn_owned({systemctl, "--user", "show", "-p", "MainPID", "--value",
                                                 wsm::product::kDaemonUnit}, o);
    if (pid < 0) return 0;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    char buf[32] = {};
    size_t len = 0;
    bool timed_out = false;
    while (out >= 0 && len < sizeof(buf) - 1) {   // a few digits and a newline; read to EOF
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) { timed_out = true; break; }
        pollfd p{out, POLLIN, 0};
        const int r = poll(&p, 1, static_cast<int>(std::min<long long>(left, 1000)));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) break;
        if (r == 0) continue;
        const ssize_t n = read(out, buf + len, sizeof(buf) - 1 - len);
        if (n <= 0) break;
        len += static_cast<size_t>(n);
    }
    if (out >= 0) close(out);
    if (timed_out) { wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200)); return 0; }
    const auto rc = wsm::runtime::wait_owned(pid, std::chrono::seconds(5));
    if (!rc) wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200));
    char* end = nullptr;
    const long v = len > 0 && rc == 0 ? std::strtol(buf, &end, 10) : 0;
    return v > 0 && end != buf ? static_cast<pid_t>(v) : 0;
}
inline pid_t unit_main_pid() { return unit_main_pid_from("/usr/bin/systemctl", std::chrono::seconds(5)); }

// AppImage mode only: the listener is the unit's own quinced (it runs from another mount, so its
// file differs from this run's) when every owner is the unit's MainPID and runs as this user. Not
// a byte comparison: after an update the running old quinced is still ours. MainPID 0: false.
inline bool listener_is_unit(const std::vector<pid_t>& pids, const std::function<pid_t()>& main_pid) {
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image || pids.empty() || !main_pid) return false;
    const pid_t mp = main_pid();
    if (mp <= 0) return false;
    return std::all_of(pids.begin(), pids.end(), [&](pid_t p) {
        struct stat st {};
        return p == mp && ::stat(("/proc/" + std::to_string(p)).c_str(), &st) == 0 && st.st_uid == ::geteuid();
    });
}

// Is this install's quinced running? AppImage mode: the unit's quinced runs from another mount, so
// the file check cannot see it; it is running when MainPID is a live process of this user (the same
// rule as listener_is_unit). Otherwise `by_file` (a process running this install's quinced file).
inline bool daemon_running(const std::function<pid_t()>& main_pid, const std::function<bool()>& by_file) {
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image) return by_file();
    const pid_t mp = main_pid ? main_pid() : 0;
    struct stat st {};
    return mp > 0 && ::stat(("/proc/" + std::to_string(mp)).c_str(), &st) == 0 && st.st_uid == ::geteuid();
}

// One request to http://127.0.0.1:<port><path> with Connection: close. timeout_ms bounds the
// whole exchange. POST sends Content-Type: application/json and "{}" when json_body is empty.
// With a token, the request is sent only when every owner of the server end of this connection
// is trusted_api_server() run by this user; otherwise the reply has status 0.
inline Reply request(const std::string& method, const std::string& path, const std::string& token,
                     const std::string& json_body = {}, uint32_t timeout_ms = 10000,
                     uint16_t port = wsm::product::kApiPort) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto wait = [&](int s, short events) {
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (left <= 0) return false;
            pollfd p{s, events, 0};
            const int r = poll(&p, 1, static_cast<int>(std::max<long long>(left, 1)));
            if (r < 0 && errno == EINTR) continue;
            return r > 0 && (p.revents & (events | POLLHUP | POLLERR));
        }
    };

    Reply reply;
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) return reply;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    bool ok = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 ||
              (errno == EINPROGRESS && wait(s, POLLOUT));
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    ok = ok && getsockopt(s, SOL_SOCKET, SO_ERROR, &so_error, &len) == 0 && so_error == 0;
    // The token goes only to this install's quinced run by this user, checked on this very
    // connection: after quinced exits, another program may hold the port (P2 review M4). The
    // server end has no owner until the server accept()s it, and none again once it has closed
    // the connection (a 503 at the cap): wait for one, but not for the whole timeout.
    // shortcut: fixed 1 s owner wait; read the row's TCP state if a loaded quinced accepts slower.
    if (ok && !token.empty()) {
        sockaddr_in me{};
        socklen_t me_len = sizeof(me);
        ok = getsockname(s, reinterpret_cast<sockaddr*>(&me), &me_len) == 0;
        const auto owner_deadline = std::min(deadline, Clock::now() + std::chrono::seconds(1));
        std::vector<pid_t> server;
        while (ok && (server = wsm::core::loopback_tcp_owners(port, ntohs(me.sin_port))).empty()) {
            ok = Clock::now() < owner_deadline;
            if (ok) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        // AppImage mode: the unit's quinced runs from another mount, so it is the unit's MainPID instead.
        ok = ok && (wsm::core::all_api_servers(server, wsm::core::trusted_api_server()) || listener_is_unit(server, unit_main_pid));
    }

    const bool post = method == "POST";
    const std::string body = post && json_body.empty() ? std::string("{}") : json_body;
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
    if (post) req += "Content-Type: application/json\r\n";
    if (post || !body.empty()) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "Connection: close\r\n\r\n" + body;

    for (size_t sent = 0; ok && sent < req.size();) {
        const ssize_t n = send(s, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n > 0) sent += static_cast<size_t>(n);
        else ok = n < 0 && (errno == EINTR || ((errno == EAGAIN || errno == EWOULDBLOCK) && wait(s, POLLOUT)));
    }
    std::string raw;
    char buf[4096];
    while (ok) {
        const ssize_t n = recv(s, buf, sizeof(buf), 0);
        if (n > 0) {
            raw.append(buf, static_cast<size_t>(n));
            if (raw.size() > kMaxReplyBytes) { ok = false; raw.clear(); }
        }
        else if (n == 0) break;  // server closed: the reply is complete
        else if (errno != EINTR && ((errno != EAGAIN && errno != EWOULDBLOCK) || !wait(s, POLLIN))) { ok = false; raw.clear(); }
    }
    close(s);
    const size_t head_end = raw.find("\r\n\r\n");
    if (ok && raw.rfind("HTTP/1.", 0) == 0 && raw.size() > 12 && head_end != std::string::npos) {
        reply.status = std::atoi(raw.substr(9, 3).c_str());
        reply.body = raw.substr(head_end + 4);
        std::string head = raw.substr(0, head_end + 2);
        std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const size_t at = head.find("\r\ncontent-type:");
        if (at != std::string::npos) {
            const size_t from = head.find_first_not_of(" \t", at + 15);
            const size_t to = head.find("\r\n", at + 15);
            if (from < to) reply.content_type = raw.substr(from, raw.find_last_not_of(" \t", to - 1) + 1 - from);
        }
    }
    return reply;
}

// systemctl --user start quinced.service, bounded to 10 s, stderr to /dev/null. True on exit 0.
inline bool start_quinced_unit() {
    const int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd < 0) return false;
    wsm::runtime::SpawnOptions o;
    o.stdio = {-1, -1, null_fd};
    const pid_t pid = wsm::runtime::spawn_owned({"/usr/bin/systemctl", "--user", "start", wsm::product::kDaemonUnit}, o);
    close(null_fd);
    if (pid < 0) return false;
    const auto rc = wsm::runtime::wait_owned(pid, std::chrono::seconds(10));
    if (!rc) wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200));
    return rc == 0;
}

// Makes sure this install's quinced serves port, so the API token may be sent there (M3). Only
// <exe_dir>/quinced is trusted (verify). When nothing answers, starts quinced.service (skipped
// under QUINCE_ROOT: the unit runs with the manager's environment, not this root; and always, with
// no spawn, when APPIMAGE is set), else spawns
// <exe_dir>/quinced detached with the CLI's environment, then waits polls x (100 ms + a 300 ms
// probe). Returns "" when quinced serves port, else the reason (at once when <exe_dir>/quinced is
// not an executable file). A second concurrent spawn exits on quinced's single-instance lock.
inline std::string ensure_service(const std::filesystem::path& exe_dir, uint16_t port = wsm::product::kApiPort, int polls = 100,
                                  const std::function<bool()>& start_unit = start_quinced_unit,
                                  const std::function<bool(const std::filesystem::path&, uint16_t)>& verify = wsm::core::verify_api_listener,
                                  const std::function<pid_t()>& main_pid = unit_main_pid) {
    const auto daemon = exe_dir / wsm::product::kDaemonExe;
    const std::string where = "127.0.0.1:" + std::to_string(port);
    auto up = [port] { return request("GET", "/api/health", {}, {}, 300, port).status != 0; };
    auto verified = [&]() -> std::string {
        if (verify(daemon, port) || listener_is_unit(wsm::core::tcp_listener_owners(port), main_pid)) return {};   // same file, or the unit's quinced; same user
        // Also when quinced.service runs another install's quinced (its ExecStart is not <exe_dir>).
        return "Another program, not this Quince's quinced, is listening on " + where + ". The API token is not sent to it.";
    };
    const std::string failed = "Quince's service (" + std::string(wsm::product::kDaemonUnit) + ") didn't start on " + where + ".";
    // A relative or empty dir would let env search PATH for quinced (F-07).
    if (!exe_dir.is_absolute()) return failed;
    if (up()) return verified();
    // In an AppImage the mount path changes every run: only the unit (its ExecStart is the stable link) starts quinced.
    const char* image = std::getenv("APPIMAGE");
    const bool appimage = image && *image;
    if (appimage) {
        if (!start_unit()) return failed;
    } else if (wsm::core::dev_root_set() || !start_unit()) {
        struct stat st {};
        if (::stat(daemon.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || ::access(daemon.c_str(), X_OK) != 0)
            return failed + " " + daemon.string() + " is not an executable file.";
        if (wsm::runtime::spawn_detached({"/usr/bin/env", "-u", "INVOCATION_ID", "-u", "JOURNAL_STREAM", "-u", "QUINCEENV",
                                          daemon.string()}, "/") < 0)   // cwd /: keeps no directory busy
            return failed;
    }
    for (int i = 0; i < polls; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (up()) return verified();
    }
    return failed;
}

// The instance quinced works on ("instance" of GET /api/vm/status; L-302): the Manager and wsmac
// are separate processes and follow it instead of the default-instance file. nullopt when
// quinced does not answer or sends no instance.
inline std::optional<std::string> service_instance(const std::string& token, uint16_t port = wsm::product::kApiPort) {
    const Reply r = request("GET", "/api/vm/status", token, {}, 5000, port);
    const auto j = nlohmann::json::parse(r.body, nullptr, false);
    if (r.status != 200 || !j.is_object() || !j.contains("instance") || !j["instance"].is_string()) return std::nullopt;
    return j["instance"].get<std::string>();
}

// POSTs to a job route, then polls GET /api/jobs every 300 ms until the job ends, and returns
// its result. A failed job gives {"ok":false,"error":...}; a reply that is not a job (an
// immediate error such as 404) is returned as is; no reply or no end within timeout_ms: nullopt.
// on_status, when set, sees each job status polled while the job runs ("stage", "percent").
inline std::optional<nlohmann::json> run_job(const std::string& path, const nlohmann::json& body, const std::string& token,
                                             uint32_t timeout_ms, uint16_t port = wsm::product::kApiPort,
                                             const std::function<void(const nlohmann::json&)>& on_status = {},
                                             int* start_status = nullptr) {   // start_status: the HTTP status of the POST
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto left_ms = [&] {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return static_cast<uint32_t>(std::clamp<long long>(left, 0, 10000));
    };
    const Reply started = request("POST", path, token, body.dump(), left_ms(), port);
    if (start_status) *start_status = started.status;
    const auto reply = nlohmann::json::parse(started.body, nullptr, false);
    if (started.status == 0 || reply.is_discarded()) return std::nullopt;
    if (started.status != 202 || !reply.contains("job")) return reply;
    const std::string status_path = "/api/jobs?id=" + std::to_string(reply["job"].get<uint64_t>());
    while (left_ms() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(300, left_ms())));
        const Reply polled = request("GET", status_path, token, {}, left_ms(), port);
        const auto st = nlohmann::json::parse(polled.body, nullptr, false);
        if (polled.status == 404) return nlohmann::json{{"ok", false}, {"error", "The operation's result was lost."}};
        if (polled.status != 200 || !st.is_object()) continue;
        const std::string state = st.value("state", "");
        if (state == "done") return st.value("result", nlohmann::json::object());
        if (state == "failed") return nlohmann::json{{"ok", false}, {"error", st.value("error", "")}};
        if (on_status) on_status(st);
    }
    return std::nullopt;
}

} // namespace wsm::api
