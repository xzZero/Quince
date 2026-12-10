#include "wsm/http_server.hpp"

#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <optional>

namespace wsm::http {

struct HttpServer::Shared {
    std::mutex m;
    std::condition_variable cv;
    int active = 0;
};

namespace {

using Clock = std::chrono::steady_clock;

void send_all(SOCKET s, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const int n = send(s, data.data() + sent, static_cast<int>(std::min<size_t>(data.size() - sent, 65536)), 0);
        if (n <= 0) return;
        sent += static_cast<size_t>(n);
    }
}

void send_error(SOCKET s, int status, const char* text) {
    send_all(s, serialize_response(json_response(status, {{"ok", false}, {"error", text}})));
}

// Waits until s is readable or the deadline passes.
bool wait_readable(SOCKET s, Clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
    if (left <= 0) return false;
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{static_cast<long>(left / 1000000), static_cast<long>(left % 1000000)};
    return select(0, &fds, nullptr, nullptr, &tv) > 0;
}

// After an early reply (413/400), drain what the client still sends so closesocket does not
// reset the connection before the client has read the reply.
void close_after_reply(SOCKET s, Clock::time_point deadline) {
    shutdown(s, SD_SEND);
    deadline = std::min(deadline, Clock::now() + std::chrono::seconds(1));
    char buf[4096];
    while (wait_readable(s, deadline) && recv(s, buf, sizeof(buf), 0) > 0) {}
    closesocket(s);
}

// Content-Length announced in the head, 0 when absent, nullopt when unreadable.
std::optional<size_t> announced_length(std::string head) {
    for (char& c : head) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t at = head.find("\r\ncontent-length:");
    if (at == std::string::npos) return size_t{0};
    size_t i = at + 17;
    while (i < head.size() && (head[i] == ' ' || head[i] == '\t')) ++i;
    size_t value = 0;
    auto [end, ec] = std::from_chars(head.data() + i, head.data() + head.size(), value);
    if (ec != std::errc()) return std::nullopt;
    return value;
}

void serve_connection(SOCKET s, const ApiRouter& router, const HttpServerLimits& limits) {
    const auto deadline = Clock::now() + limits.read_deadline;
    std::string raw;
    std::optional<size_t> expected;  // total request size, once the head is complete
    char buf[4096];
    for (;;) {
        if (!wait_readable(s, deadline)) { closesocket(s); return; }  // deadline: no response
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) { closesocket(s); return; }
        raw.append(buf, static_cast<size_t>(n));
        if (!expected) {
            const size_t head_end = raw.find("\r\n\r\n");
            if (head_end != std::string::npos) {
                const auto length = announced_length(raw.substr(0, head_end));
                // An unreadable length is left to the parser, which rejects it.
                expected = head_end + 4 + (length ? *length : 0);
                if (length && *length > limits.max_request_bytes) expected = limits.max_request_bytes + 1;
            }
        }
        if ((expected && *expected > limits.max_request_bytes) || raw.size() > limits.max_request_bytes) {
            send_error(s, 413, "Request too large.");
            close_after_reply(s, deadline);
            return;
        }
        if (expected && raw.size() >= *expected) break;
    }
    auto req = parse_http_request(raw);
    if (!req) {
        send_error(s, 400, "Bad request.");
        close_after_reply(s, deadline);
        return;
    }
    // The router finds the client's process from these (H5: is it QEMU, i.e. the guest?).
    sockaddr_in peer{}, local{};
    int peer_len = sizeof(peer), local_len = sizeof(local);
    if (getpeername(s, reinterpret_cast<sockaddr*>(&peer), &peer_len) == 0 &&
        getsockname(s, reinterpret_cast<sockaddr*>(&local), &local_len) == 0) {
        req->peer_port = ntohs(peer.sin_port);
        req->local_port = ntohs(local.sin_port);
    } else {
        req->peer_port = req->local_port = 1;   // unknown peer: the router's lookup fails closed
    }
    std::string response;
    try {
        response = serialize_response(router.dispatch(*req));
    } catch (const std::exception& e) {
        std::cerr << "[api] dispatch failed: " << e.what() << "\n";
        response = serialize_response(json_response(500, {{"ok", false}, {"error", "Internal error."}}));
    }
    send_all(s, response);
    shutdown(s, SD_SEND);
    closesocket(s);
}

} // namespace

HttpServer::HttpServer(const ApiRouter& router, HttpServerLimits limits)
    : router_(router), limits_(limits), shared_(std::make_shared<Shared>()) {
    WSADATA wsa;
    wsa_ok_ = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

HttpServer::~HttpServer() {
    stop();
    if (wsa_ok_) WSACleanup();
}

bool HttpServer::listen(uint16_t port, std::string& err) {
    if (!wsa_ok_) { err = "Winsock is unavailable."; return false; }
    if (listen_sock_ != INVALID_SOCKET) { err = "Already listening."; return false; }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { err = "Cannot create the listen socket (" + std::to_string(WSAGetLastError()) + ")."; return false; }
    // Child processes (QEMU, reims-ctl, 7z) must not inherit the listen socket.
    SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    int excl = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    int len = sizeof(addr);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(s, SOMAXCONN) != 0 ||
        getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        err = "Cannot listen on 127.0.0.1:" + std::to_string(port) + " (" + std::to_string(WSAGetLastError()) + ").";
        closesocket(s);
        return false;
    }
    listen_sock_ = s;
    port_ = ntohs(addr.sin_port);
    return true;
}

void HttpServer::start() {
    if (listen_sock_ == INVALID_SOCKET || running_.exchange(true)) return;
    accept_thread_ = std::thread([this] { accept_loop(); });
}

void HttpServer::accept_loop() {
    while (running_.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listen_sock_, &fds);
        timeval tv{0, 100000};
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET client = accept(listen_sock_, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
        SetHandleInformation(reinterpret_cast<HANDLE>(client), HANDLE_FLAG_INHERIT, 0);
        {
            std::lock_guard<std::mutex> lock(shared_->m);
            if (shared_->active >= limits_.max_connections) {
                send_error(client, 503, "Too many connections.");
                shutdown(client, SD_SEND);
                closesocket(client);
                continue;
            }
            ++shared_->active;
        }
        try {
            std::thread([client, shared = shared_, &router = router_, limits = limits_] {
                serve_connection(client, router, limits);
                std::lock_guard<std::mutex> lock(shared->m);
                --shared->active;
                shared->cv.notify_all();
            }).detach();
        } catch (const std::system_error& e) {
            std::cerr << "[api] cannot start connection thread: " << e.what() << "\n";
            closesocket(client);
            std::lock_guard<std::mutex> lock(shared_->m);
            --shared_->active;
        }
    }
}

void HttpServer::stop() {
    const bool was_running = running_.exchange(false);
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_sock_ != INVALID_SOCKET) { closesocket(listen_sock_); listen_sock_ = INVALID_SOCKET; }
    if (!was_running) return;
    std::unique_lock<std::mutex> lock(shared_->m);
    if (!shared_->cv.wait_for(lock, std::chrono::seconds(10), [&] { return shared_->active == 0; }))
        std::cerr << "[api] stop: " << shared_->active << " connection(s) still open\n";
}

} // namespace wsm::http
