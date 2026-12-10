#pragma once
// Loopback HTTP server for the API (TD-04). One thread per connection, a cap on open
// connections, one total read deadline per request and a request size cap.
#include "wsm/api_router.hpp"

#include <winsock2.h>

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

    // Binds 127.0.0.1:port only (0 = ephemeral), exclusive and not inheritable by children.
    bool listen(uint16_t port, std::string& err);
    uint16_t port() const { return port_; }
    void start();
    // Closes the listener, joins the accept thread, waits at most 10 s for open connections.
    void stop();

private:
    struct Shared;
    void accept_loop();

    const ApiRouter& router_;
    HttpServerLimits limits_;
    SOCKET listen_sock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    bool wsa_ok_ = false;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    std::shared_ptr<Shared> shared_;
};

} // namespace wsm::http
