#pragma once
// Minimal client for the wsmacd loopback API (header-only, Winsock).
#include "wsm/api_listener.hpp"
#include "wsm/product.hpp"
#include "wsm/tcp_owner.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "wsm/api_listener.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace wsm::api {

// A longer reply (headers included) is dropped: status 0.
inline constexpr size_t kMaxReplyBytes = 16u << 20;

struct Reply {
    int status = 0;  // 0: no connection or no reply
    std::string body;
};

// One request to http://127.0.0.1:<port><path> with Connection: close. timeout_ms bounds the
// whole exchange. POST sends Content-Type: application/json and "{}" when json_body is empty.
// With a token, the request is sent only when the server end of this connection belongs to
// trusted_api_server() run by this user; otherwise the reply has status 0.
inline Reply request(const std::string& method, const std::string& path, const std::string& token,
                     const std::string& json_body = {}, DWORD timeout_ms = 10000,
                     uint16_t port = wsm::product::kApiPort) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto wait = [&](SOCKET s, bool for_write) {
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        fd_set fds, err_fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        FD_ZERO(&err_fds);
        FD_SET(s, &err_fds);
        timeval tv{static_cast<long>(left / 1000000), static_cast<long>(left % 1000000)};
        return select(0, for_write ? nullptr : &fds, for_write ? &fds : nullptr, &err_fds, &tv) > 0 &&
               FD_ISSET(s, &fds);
    };

    Reply reply;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return reply;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        u_long nonblocking = 1;
        ioctlsocket(s, FIONBIO, &nonblocking);
        bool ok = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 ||
                  (WSAGetLastError() == WSAEWOULDBLOCK && wait(s, true));
        int so_error = 0, len = sizeof(so_error);
        ok = ok && getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &len) == 0 && so_error == 0;
        // The token goes only to this install's wsmacd run by this user, checked on this very
        // connection: after wsmacd exits, another program may hold the port (P2 review M4).
        if (ok && !token.empty()) {
            sockaddr_in me{};
            int me_len = sizeof(me);
            const auto server = getsockname(s, reinterpret_cast<sockaddr*>(&me), &me_len) == 0
                                    ? wsm::core::loopback_tcp_owner(port, ntohs(me.sin_port))
                                    : std::nullopt;
            ok = server && wsm::core::process_is_api_server(*server, wsm::core::trusted_api_server());
        }

        const bool post = method == "POST";
        const std::string body = post && json_body.empty() ? std::string("{}") : json_body;
        std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n";
        if (!token.empty()) req += "Authorization: Bearer " + token + "\r\n";
        if (post) req += "Content-Type: application/json\r\n";
        if (post || !body.empty()) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        req += "Connection: close\r\n\r\n" + body;

        for (size_t sent = 0; ok && sent < req.size();) {
            const int n = send(s, req.data() + sent, static_cast<int>(std::min<size_t>(req.size() - sent, 65536)), 0);
            if (n > 0) sent += static_cast<size_t>(n);
            else ok = WSAGetLastError() == WSAEWOULDBLOCK && wait(s, true);
        }
        std::string raw;
        char buf[4096];
        while (ok) {
            const int n = recv(s, buf, sizeof(buf), 0);
            if (n > 0) {
                raw.append(buf, static_cast<size_t>(n));
                if (raw.size() > kMaxReplyBytes) { ok = false; raw.clear(); }
            }
            else if (n == 0) break;  // server closed: the reply is complete
            else if (WSAGetLastError() != WSAEWOULDBLOCK || !wait(s, false)) { ok = false; raw.clear(); }
        }
        const size_t head_end = raw.find("\r\n\r\n");
        if (ok && raw.rfind("HTTP/1.", 0) == 0 && raw.size() > 12 && head_end != std::string::npos) {
            reply.status = std::atoi(raw.substr(9, 3).c_str());
            reply.body = raw.substr(head_end + 4);
        }
        closesocket(s);
    }
    WSACleanup();
    return reply;
}

// Makes sure this install's wsmacd serves port, so the API token may be sent there (M3). When
// nothing answers, starts <exe_dir>\wsmacd.exe detached and waits for it, at most about
// 100 x (100 ms + a 300 ms probe). Returns "" when wsmacd serves port, else the reason.
inline std::string ensure_service(const std::wstring& exe_dir, uint16_t port = wsm::product::kApiPort) {
    const std::wstring path = exe_dir + L"\\" + wsm::product::kDaemonExe;
    auto up = [port] { return request("GET", "/api/health", {}, {}, 300, port).status != 0; };
    auto verified = [&]() -> std::string {
        if (wsm::core::verify_api_listener(path, port)) return {};   // P1: same file, same user
        return "Another program, not this WSMac's wsmacd.exe, is listening on 127.0.0.1:" + std::to_string(port) +
               ". The API token is not sent to it.";
    };
    if (up()) return verified();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Out of the caller's job when allowed (L4): a terminal or IDE that kills its job on exit must
    // not take wsmacd and the VM with it. A job without breakaway refuses that flag: start inside it.
    const DWORD flags = CREATE_NO_WINDOW | DETACHED_PROCESS;
    if (!CreateProcessW(path.c_str(), nullptr, nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB, nullptr,
                        exe_dir.c_str(), &si, &pi) &&
        !CreateProcessW(path.c_str(), nullptr, nullptr, nullptr, FALSE, flags, nullptr, exe_dir.c_str(), &si, &pi))
        return "WSMac's service didn't start.";
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    for (int i = 0; i < 100; ++i) {
        Sleep(100);
        if (up()) return verified();
    }
    return "WSMac's service didn't start.";
}

// The instance wsmacd works on ("instance" of GET /api/vm/status; L-302): the Manager and wsmac
// are separate processes and follow it instead of the default-instance file. nullopt when
// wsmacd does not answer or sends no instance.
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
                                             DWORD timeout_ms, uint16_t port = wsm::product::kApiPort,
                                             const std::function<void(const nlohmann::json&)>& on_status = {}) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto left_ms = [&] {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return static_cast<DWORD>(std::clamp<long long>(left, 0, 10000));
    };
    const Reply started = request("POST", path, token, body.dump(), left_ms(), port);
    const auto reply = nlohmann::json::parse(started.body, nullptr, false);
    if (started.status == 0 || reply.is_discarded()) return std::nullopt;
    if (started.status != 202 || !reply.contains("job")) return reply;
    const std::string status_path = "/api/jobs?id=" + std::to_string(reply["job"].get<uint64_t>());
    while (left_ms() > 0) {
        Sleep(std::min<DWORD>(300, left_ms()));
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
