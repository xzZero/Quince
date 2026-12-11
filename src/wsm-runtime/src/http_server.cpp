#include "wsm/http_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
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

// A client that never reads holds its connection slot at most this long for the whole reply.
// (SO_SNDTIMEO is per send() call and restarts after each partial send, so it is not a bound.)
constexpr std::chrono::seconds kSendDeadline{5};

// One stderr line per second at most: a failing accept() must not flood the log.
void log_accept_error(const char* what, int err) {
    static std::atomic<int64_t> last{0};
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
    int64_t prev = last.load();
    if (now != prev && last.compare_exchange_strong(prev, now))
        std::cerr << "[api] " << what << " failed: " << std::strerror(err) << "\n";
}

void send_all(int s, const std::string& data) {
    const auto deadline = Clock::now() + kSendDeadline;
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = send(s, data.data() + sent, data.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) { sent += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return;
        pollfd p{s, POLLOUT, 0};
        if (poll(&p, 1, static_cast<int>(left)) < 0 && errno != EINTR) return;
    }
}

void send_error(int s, int status, const char* text) {
    send_all(s, serialize_response(json_response(status, {{"ok", false}, {"error", text}})));
}

// Waits until s is readable or the deadline passes.
bool wait_readable(int s, Clock::time_point deadline) {
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        pollfd p{s, POLLIN, 0};
        const int r = poll(&p, 1, static_cast<int>(std::max<long long>(left, 1)));
        if (r < 0 && errno == EINTR) continue;
        return r > 0;
    }
}

// After an early reply (413/400), drain what the client still sends so close() does not
// reset the connection before the client has read the reply.
void close_after_reply(int s, Clock::time_point deadline) {
    shutdown(s, SHUT_WR);
    deadline = std::min(deadline, Clock::now() + std::chrono::seconds(1));
    char buf[4096];
    while (wait_readable(s, deadline) && recv(s, buf, sizeof(buf), 0) > 0) {}
    close(s);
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

void serve_connection(int s, const ApiRouter& router, const HttpServerLimits& limits) {
    const auto deadline = Clock::now() + limits.read_deadline;
    std::string raw;
    std::optional<size_t> expected;  // total request size, once the head is complete
    char buf[4096];
    for (;;) {
        if (!wait_readable(s, deadline)) { close(s); return; }  // deadline: no response
        const ssize_t n = recv(s, buf, sizeof(buf), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(s); return; }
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
    socklen_t peer_len = sizeof(peer), local_len = sizeof(local);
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
    shutdown(s, SHUT_WR);
    close(s);
}

} // namespace

HttpServer::HttpServer(const ApiRouter& router, HttpServerLimits limits)
    : router_(router), limits_(limits), shared_(std::make_shared<Shared>()) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::listen(uint16_t port, std::string& err) {
    if (listen_fd_ >= 0) { err = "Already listening."; return false; }
    const std::string where = "127.0.0.1:" + std::to_string(port);
    // Child processes (QEMU, reims-ctl) must not inherit the listen socket: SOCK_CLOEXEC.
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { err = std::string("Cannot create the listen socket (") + std::strerror(errno) + ")."; return false; }
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    socklen_t len = sizeof(addr);
    const int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake < 0 || bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(s, SOMAXCONN) != 0 ||
        getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        err = "Cannot listen on " + where + " (" + std::strerror(errno) + ").";
        close(s);
        if (wake >= 0) close(wake);
        return false;
    }
    listen_fd_ = s;
    wake_fd_ = wake;
    port_ = ntohs(addr.sin_port);
    return true;
}

void HttpServer::start() {
    if (listen_fd_ < 0 || running_.exchange(true)) return;
    accept_thread_ = std::thread([this] { accept_loop(); });
}

void HttpServer::accept_loop() {
    while (running_.load()) {
        pollfd fds[2] = {{listen_fd_, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
        const int r = poll(fds, 2, -1);
        if (r < 0) {
            if (errno != EINTR) {   // keep serving: back off instead of spinning or giving up
                log_accept_error("poll", errno);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        if (fds[1].revents) break;   // stop()
        if (!(fds[0].revents & POLLIN)) continue;
        const int client = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            const int e = errno;
            if (e == EINTR || e == EAGAIN || e == ECONNABORTED) continue;
            log_accept_error("accept", e);
            // Out of fds: the connection stays queued and poll() stays readable, so wait.
            if (e == EMFILE || e == ENFILE || e == ENOBUFS || e == ENOMEM)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(shared_->m);
            if (shared_->active >= limits_.max_connections) {
                send_error(client, 503, "Too many connections.");
                shutdown(client, SHUT_WR);
                close(client);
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
            close(client);
            std::lock_guard<std::mutex> lock(shared_->m);
            --shared_->active;
        }
    }
}

void HttpServer::stop() {
    const bool was_running = running_.exchange(false);
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        if (write(wake_fd_, &one, sizeof one) < 0) {}   // EAGAIN: already signalled
    }
    // Joined before the fds close, so the accept thread never polls a number reused elsewhere.
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_fd_ >= 0) { close(listen_fd_); listen_fd_ = -1; }
    if (wake_fd_ >= 0) { close(wake_fd_); wake_fd_ = -1; }
    if (!was_running) return;
    std::unique_lock<std::mutex> lock(shared_->m);
    if (!shared_->cv.wait_for(lock, std::chrono::seconds(10), [&] { return shared_->active == 0; }))
        std::cerr << "[api] stop: " << shared_->active << " connection(s) still open\n";
}

} // namespace wsm::http
