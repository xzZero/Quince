#pragma once
// Loopback HTTP server for the API (TD-04). One thread per connection, a cap on open
// connections, one total read deadline per request and a request size cap.
#include "wsm/api_router.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace wsm::http {

struct HttpServerLimits {
    int max_connections = 32;
    std::chrono::milliseconds read_deadline{5000};  // headers plus body, per connection
    size_t max_request_bytes = 262144;
};

class HttpServer {
public:
    // router must outlive the server, including connections still open after stop() gives up.
    explicit HttpServer(const ApiRouter& router, HttpServerLimits limits = {});
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Binds 127.0.0.1:port only (0 = ephemeral), close-on-exec. SO_REUSEADDR lets a restart bind
    // over TIME_WAIT; a second live listener on the port still fails.
    bool listen(uint16_t port, std::string& err);
    uint16_t port() const { return port_; }
    void start();
    // Wakes and joins the accept thread, closes the listener, waits at most 10 s for open connections.
    void stop();

private:
    struct Shared;
    void accept_loop();

    const ApiRouter& router_;
    HttpServerLimits limits_;
    int listen_fd_ = -1;
    int wake_fd_ = -1;  // eventfd: closing a listening fd does not wake poll/accept on Linux
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    std::shared_ptr<Shared> shared_;
};

} // namespace wsm::http
